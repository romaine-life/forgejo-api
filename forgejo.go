// Package forgejo is a small client for the home Forgejo's API (forgejo.romaine.life,
// nelsong6/forgejo): what the pr tools read and do to a pull request there. It signs in
// with the token git's credential helper holds for the host, the same credential git
// uses over HTTPS, so there is one sign-in to keep.
package forgejo

import (
	"bufio"
	"bytes"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"regexp"
	"strings"

	"forgejo.romaine.life/romaine-life/netclient"
)

// Host is the home Forgejo.
const Host = "forgejo.romaine.life"

// Client calls Forgejo's API as the token's user.
type Client struct {
	Base  string
	Token string
	HTTP  *http.Client
}

// New signs in with the credential git holds for Host (git credential fill, which Git
// Credential Manager answers), never prompting.
func New() (*Client, error) {
	if t := os.Getenv("FORGEJO_TOKEN"); t != "" {
		return &Client{Base: "https://" + Host + "/api/v1", Token: t, HTTP: netclient.Client()}, nil
	}
	cmd := exec.Command("git", "credential", "fill")
	cmd.Stdin = strings.NewReader("protocol=https\nhost=" + Host + "\n\n")
	cmd.Env = append(os.Environ(), "GIT_TERMINAL_PROMPT=0", "GCM_INTERACTIVE=never")
	out, err := cmd.Output()
	if err != nil {
		return nil, fmt.Errorf("no sign-in for %s in git's credential helper: store a Forgejo access token with `git credential approve` (README, Forgejo)", Host)
	}
	token := ""
	sc := bufio.NewScanner(bytes.NewReader(out))
	for sc.Scan() {
		if v, ok := strings.CutPrefix(sc.Text(), "password="); ok {
			token = v
		}
	}
	if token == "" {
		return nil, fmt.Errorf("git's credential helper has no token for %s", Host)
	}
	return &Client{Base: "https://" + Host + "/api/v1", Token: token, HTTP: netclient.Client()}, nil
}

// ErrNotFound is a 404. It is Forgejo saying a thing is missing only when Forgejo
// Answers: while the NAS is down, home DNS can hand out Forgejo's public address,
// where nginx answers 404 to every path.
var ErrNotFound = errors.New("not found")

// ErrUnreachable is Forgejo not answering: no connection, or the proxy in front of it
// answering for it while it starts.
var ErrUnreachable = errors.New("Forgejo isn't answering")

// ErrRedirected is Forgejo answering a write with a redirect: the repository the path names
// has moved (a transfer or rename leaves a 301 at its old address). Go's client would follow
// it as a GET, a read that answers 2xx and writes nothing, so a write never follows one.
var ErrRedirected = errors.New("a write is not sent through a redirect: name the repository by its new address")

// Do calls method path (relative to /api/v1) with body as JSON and decodes the reply
// into out when it is not nil. A write (any method but GET and HEAD) answered with a redirect
// fails with ErrRedirected.
func (c *Client) Do(method, path string, body, out any) error {
	var rd io.Reader
	if body != nil {
		b, err := json.Marshal(body)
		if err != nil {
			return err
		}
		rd = bytes.NewReader(b)
	}
	req, err := http.NewRequest(method, c.Base+path, rd)
	if err != nil {
		return err
	}
	req.Header.Set("Authorization", "token "+c.Token)
	req.Header.Set("Accept", "application/json")
	if body != nil {
		req.Header.Set("Content-Type", "application/json")
	}
	hc := c.HTTP
	write := method != http.MethodGet && method != http.MethodHead
	if write {
		stay := *c.HTTP
		stay.CheckRedirect = func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }
		hc = &stay
	}
	resp, err := hc.Do(req)
	if err != nil {
		return fmt.Errorf("%w: %w", ErrUnreachable, err)
	}
	defer resp.Body.Close()
	if write && resp.StatusCode/100 == 3 {
		return fmt.Errorf("%s %s: %s to %s: %w", method, path, resp.Status, resp.Header.Get("Location"), ErrRedirected)
	}
	switch resp.StatusCode {
	case http.StatusNotFound:
		return fmt.Errorf("%s %s: %w", method, path, ErrNotFound)
	case http.StatusBadGateway, http.StatusServiceUnavailable, http.StatusGatewayTimeout:
		return fmt.Errorf("%s %s: %s: %w", method, path, resp.Status, ErrUnreachable)
	}
	if resp.StatusCode/100 != 2 {
		msg, _ := io.ReadAll(io.LimitReader(resp.Body, 400))
		return fmt.Errorf("%s %s: %s %s", method, path, resp.Status, strings.TrimSpace(string(msg)))
	}
	if out == nil {
		return nil
	}
	return json.NewDecoder(resp.Body).Decode(out)
}

// Get is Do with GET.
func (c *Client) Get(path string, out any) error { return c.Do("GET", path, nil, out) }

// Answers says whether Forgejo itself is answering, signed in.
func (c *Client) Answers() bool { return c.Get("/version", nil) == nil }

// PR is the part of a pull request the pr tools read.
type PR struct {
	Number   int     `json:"number"`
	Title    string  `json:"title"`
	Body     string  `json:"body"`
	HTMLURL  string  `json:"html_url"`
	State    string  `json:"state"` // open, closed
	Merged   bool    `json:"merged"`
	MergedAt string  `json:"merged_at"`
	Created  string  `json:"created_at"`
	Draft    bool    `json:"draft"`
	Labels   []Label `json:"labels"`
	// Mergeable is false when the branch conflicts with its base.
	Mergeable      bool   `json:"mergeable"`
	MergeCommitSHA string `json:"merge_commit_sha"`
	Head           struct {
		Ref string `json:"ref"`
		SHA string `json:"sha"`
	} `json:"head"`
	Base struct {
		Ref string `json:"ref"`
	} `json:"base"`
	RequestedReviewers []struct {
		Login string `json:"login"`
	} `json:"requested_reviewers"`
}

// PR reads one pull request.
func (c *Client) PR(repo string, n int) (*PR, error) {
	var pr PR
	return &pr, c.Get(fmt.Sprintf("/repos/%s/pulls/%d", repo, n), &pr)
}

// Status is one commit status, which is how Forgejo Actions reports each job.
type Status struct {
	Context     string `json:"context"`
	Status      string `json:"status"` // pending, success, error, failure, warning
	Description string `json:"description"`
	TargetURL   string `json:"target_url"`
	Created     string `json:"created_at"`
}

// ClosedPRs lists up to limit of the repo's PRs closed most recently, merged or not.
func (c *Client) ClosedPRs(repo string, limit int) ([]PR, error) {
	var out []PR
	return out, c.Get(fmt.Sprintf("/repos/%s/pulls?state=closed&sort=recentupdate&limit=%d", repo, limit), &out)
}

// PRByHead is the repo's PR from branch head, open or among the 50 closed most recently,
// or nil with none.
func (c *Client) PRByHead(repo, head string) (*PR, error) {
	var open []PR
	if err := c.Get(fmt.Sprintf("/repos/%s/pulls?state=open&limit=50", repo), &open); err != nil {
		return nil, err
	}
	closed, err := c.ClosedPRs(repo, 50)
	if err != nil {
		return nil, err
	}
	for _, pr := range append(open, closed...) {
		if pr.Head.Ref == head {
			return &pr, nil
		}
	}
	return nil, nil
}

// OpenTakeUp is the repo's open take-up PR, on deps/<run id>, or nil with none. The
// take-up template keeps one open, closing older ones as superseded (pipeline-templates
// suites/deps-pr.mjs); with more, the newest.
func (c *Client) OpenTakeUp(repo string) (*PR, error) {
	var open []PR
	if err := c.Get(fmt.Sprintf("/repos/%s/pulls?state=open&limit=50", repo), &open); err != nil {
		return nil, err
	}
	var found *PR
	for i, pr := range open {
		if takeUpBranch.MatchString(pr.Head.Ref) && (found == nil || pr.Number > found.Number) {
			found = &open[i]
		}
	}
	return found, nil
}

var takeUpBranch = regexp.MustCompile(`^deps/[0-9]+$`)

// Statuses is the newest status per context on sha.
func (c *Client) Statuses(repo, sha string) ([]Status, error) {
	var combined struct {
		Statuses []Status `json:"statuses"`
	}
	if err := c.Get(fmt.Sprintf("/repos/%s/commits/%s/status?limit=100", repo, sha), &combined); err != nil {
		return nil, err
	}
	return combined.Statuses, nil
}

// Run is what the API says of a run.
type Run struct {
	ID        int64  `json:"id"`
	Workflow  string `json:"workflow_id"`
	CommitSHA string `json:"commit_sha"`
	Status    string `json:"status"`
	Created   string `json:"created"`
	Started   string `json:"started"`
	Stopped   string `json:"stopped"`
	// Index is its number in the repo, as a status's target URL and its page name it.
	Index   int    `json:"index_in_repo"`
	Event   string `json:"event"`
	HTMLURL string `json:"html_url"`
	// Title is what Forgejo heads the run with: a pull request's or a commit's title, or a
	// dispatched workflow's name. Ref is the branch or pull request it ran on ("main",
	// "#13"), Trigger the event that started it (push, pull_request, workflow_dispatch).
	Title   string `json:"title"`
	Ref     string `json:"prettyref"`
	Trigger string `json:"trigger_event"`
}

// Over says the run has ended.
func (r Run) Over() bool {
	switch r.Status {
	case "success", "failure", "cancelled", "skipped":
		return true
	}
	return false
}

// CommitRuns lists the repo's runs on the commit sha, newest first, whatever started them.
// Forgejo writes commit statuses only for a push's or a pull request's run, so a run a
// workflow_dispatch started (the release protocol's, strip-owner's) shows in this list
// alone (phone run 53, which released v0.1.8 while its commit showed only the cancelled
// run 52). The list is filtered on the commit here as well as by Forgejo.
func (c *Client) CommitRuns(repo, sha string) ([]Run, error) {
	var page struct {
		Runs []Run `json:"workflow_runs"`
	}
	if err := c.Get(fmt.Sprintf("/repos/%s/actions/runs?head_sha=%s&limit=50", repo, url.QueryEscape(sha)), &page); err != nil {
		return nil, err
	}
	var out []Run
	for _, r := range page.Runs {
		if r.CommitSHA == sha {
			out = append(out, r)
		}
	}
	return out, nil
}

// Run reads the repo's run numbered index, as a status's target URL names it (not its
// API id), or a zero Run with no such run.
func (c *Client) Run(repo string, index int) (Run, error) {
	var page struct {
		Runs []Run `json:"workflow_runs"`
	}
	if err := c.Get(fmt.Sprintf("/repos/%s/actions/runs?run_number=%d&limit=1", repo, index), &page); err != nil {
		return Run{}, err
	}
	if len(page.Runs) == 0 {
		return Run{}, nil
	}
	return page.Runs[0], nil
}

// Step is one step of a job. Number is what a step's log is asked for by: 0 is always
// "Set up job" and the last is always "Complete job".
type Step struct {
	Number int    `json:"number"`
	Name   string `json:"name"`
	Status string `json:"status"`
	// Started and Stopped are RFC 3339, null until the step starts and stops.
	Started string `json:"started"`
	Stopped string `json:"stopped"`
}

// Job is one job of a run. Only Client.Job fills in Steps.
type Job struct {
	ID      int64    `json:"id"`
	Name    string   `json:"name"`
	Status  string   `json:"status"` // waiting, blocked, running, success, failure, cancelled, skipped
	Needs   []string `json:"needs"`
	RunsOn  []string `json:"runs_on"`
	HTMLURL string   `json:"html_url"`
	TaskID  int64    `json:"task_id"`
	Steps   []Step   `json:"steps"`
	// Outputs are the job-level outputs its current task (TaskID) set, by name: empty for a
	// job with no task yet, one whose task set none, or a Forgejo from before it gave them
	// (nelsong6/forgejo-source, FORGEJO-75). A rerun's new task starts with none. The one
	// the strip reads is `delivered`, what the job says it delivered (SO-4).
	Outputs map[string]string `json:"outputs"`
}

// Jobs lists a run's jobs; runID is its API id, not its number.
func (c *Client) Jobs(repo string, runID int64) ([]Job, error) {
	var out []Job
	return out, c.Get(fmt.Sprintf("/repos/%s/actions/runs/%d/jobs", repo, runID), &out)
}

// Job reads one job with its steps.
func (c *Client) Job(repo string, id int64) (*Job, error) {
	var job Job
	return &job, c.Get(fmt.Sprintf("/repos/%s/actions/jobs/%d", repo, id), &job)
}

// ErrNoLog is a job Forgejo holds no log for: it has not started, its log expired, or
// it stopped before running anything, which Forgejo answers with a 500.
var ErrNoLog = errors.New("no log")

// jobLog asks for a log from offset. Past the end is no bytes and no error, so a reader
// can ask what a running job has added.
func (c *Client) jobLog(path string, offset int64) ([]byte, error) {
	req, err := http.NewRequest("GET", c.Base+path, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Authorization", "token "+c.Token)
	req.Header.Set("Accept", "text/plain")
	if offset > 0 {
		req.Header.Set("Range", fmt.Sprintf("bytes=%d-", offset))
	}
	resp, err := c.HTTP.Do(req)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode == http.StatusRequestedRangeNotSatisfiable {
		return nil, nil
	}
	if resp.StatusCode/100 == 2 {
		return io.ReadAll(resp.Body)
	}
	var problem struct {
		Message string `json:"message"`
	}
	json.NewDecoder(io.LimitReader(resp.Body, 4096)).Decode(&problem)
	if strings.Contains(problem.Message, "file does not exist") {
		// Its storage error ("dbfs open actions_log/: file does not exist") says only
		// that no log file was ever made; why is the job's to say (pr.noLogReason).
		return nil, fmt.Errorf("%w: Forgejo never stored one for it", ErrNoLog)
	}
	if resp.StatusCode == http.StatusNotFound {
		return nil, fmt.Errorf("%w: %s", ErrNoLog, problem.Message)
	}
	return nil, fmt.Errorf("GET %s: %s %s", path, resp.Status, problem.Message)
}

// JobLog reads a job's whole log from offset: a running job's log so far. The offsets
// hold across the job's end, when Forgejo moves the log to its file.
func (c *Client) JobLog(repo string, id, offset int64) ([]byte, error) {
	return c.jobLog(fmt.Sprintf("/repos/%s/actions/jobs/%d/logs", repo, id), offset)
}

// StepLog reads one step's slice of a job's log.
func (c *Client) StepLog(repo string, id int64, step int) ([]byte, error) {
	return c.jobLog(fmt.Sprintf("/repos/%s/actions/jobs/%d/logs?step=%d", repo, id, step), 0)
}

// AttemptLog reads one attempt's log of a job, 1 being its first run: a rerun keeps
// every earlier attempt's log, while JobLog reads only the latest. A step of 0 or more
// reads only that step's slice.
func (c *Client) AttemptLog(repo string, id int64, attempt, step int) ([]byte, error) {
	path := fmt.Sprintf("/repos/%s/actions/jobs/%d/logs?attempt=%d", repo, id, attempt)
	if step >= 0 {
		path += fmt.Sprintf("&step=%d", step)
	}
	return c.jobLog(path, 0)
}

// workflowDirs are the folders Forgejo Actions runs workflows from.
var workflowDirs = []string{".forgejo/workflows", ".gitea/workflows", ".github/workflows"}

// HasWorkflows is whether ref has a workflow file for Forgejo Actions to run.
func (c *Client) HasWorkflows(repo, ref string) (bool, error) {
	for _, dir := range workflowDirs {
		var files []struct {
			Name string `json:"name"`
		}
		err := c.Get(fmt.Sprintf("/repos/%s/contents/%s?ref=%s", repo, dir, url.QueryEscape(ref)), &files)
		if errors.Is(err, ErrNotFound) {
			continue
		}
		if err != nil {
			return false, err
		}
		for _, f := range files {
			if strings.HasSuffix(f.Name, ".yml") || strings.HasSuffix(f.Name, ".yaml") {
				return true, nil
			}
		}
	}
	return false, nil
}

// Behind is how many commits of base the head lacks.
func (c *Client) Behind(repo, base, head string) (int, error) {
	var cmp struct {
		TotalCommits int `json:"total_commits"`
	}
	err := c.Get(fmt.Sprintf("/repos/%s/compare/%s...%s", repo, url.PathEscape(head), url.PathEscape(base)), &cmp)
	return cmp.TotalCommits, err
}

// Review is one review's author and verdict.
type Review struct {
	User struct {
		Login string `json:"login"`
	} `json:"user"`
	State string `json:"state"` // APPROVED, REQUEST_CHANGES, COMMENT, PENDING
	ID    int64  `json:"id"`
}

// Reviews lists a pull request's reviews.
func (c *Client) Reviews(repo string, n int) ([]Review, error) {
	var out []Review
	return out, c.Get(fmt.Sprintf("/repos/%s/pulls/%d/reviews?limit=50", repo, n), &out)
}

// Comment is a conversation or review comment.
type Comment struct {
	User struct {
		Login string `json:"login"`
	} `json:"user"`
	Body string `json:"body"`
	Path string `json:"path"`
	Line int    `json:"position"`
}

// Comments lists the conversation's comments.
func (c *Client) Comments(repo string, n int) ([]Comment, error) {
	var out []Comment
	return out, c.Get(fmt.Sprintf("/repos/%s/issues/%d/comments?limit=50", repo, n), &out)
}

// ReviewComments lists one review's line comments.
func (c *Client) ReviewComments(repo string, n int, review int64) ([]Comment, error) {
	var out []Comment
	return out, c.Get(fmt.Sprintf("/repos/%s/pulls/%d/reviews/%d/comments", repo, n, review), &out)
}

// UpdateBranch merges the base into the pull request's branch.
func (c *Client) UpdateBranch(repo string, n int) error {
	return c.Do("POST", fmt.Sprintf("/repos/%s/pulls/%d/update?style=merge", repo, n), nil, nil)
}

// tryLater is how Forgejo words its refusal, hard-coded there, not translated.
const tryLater = "Please try again later"

// ErrTryLater is a merge refused because the PR isn't mergeable right now: Forgejo is
// checking it against a base that just moved, or it conflicts. One word covers both.
var ErrTryLater = errors.New("not mergeable right now")

// Merge squash-merges head and deletes the branch, returning once both are done. force
// merges past required checks that haven't passed, as an admin may (AGENT-237).
//
// merge_when_checks_succeed is never sent. Forgejo ignores head_commit_id on a scheduled
// merge, and nothing fires a schedule on a PR that is already green until the next
// status, approval or push to its base, which can be never (AHT-22).
func (c *Client) Merge(repo string, n int, head string, force bool) error {
	if head == "" {
		return errors.New("the verified head is required for a merge")
	}
	err := c.Do("POST", fmt.Sprintf("/repos/%s/pulls/%d/merge", repo, n), map[string]any{
		"Do": "squash", "delete_branch_after_merge": true, "head_commit_id": head, "force_merge": force,
	}, nil)
	if err != nil && strings.Contains(err.Error(), tryLater) {
		return fmt.Errorf("%w: %v", ErrTryLater, err)
	}
	return err
}

// SetTitle changes a pull request's title (Forgejo marks a draft with a "WIP:" prefix).
func (c *Client) SetTitle(repo string, n int, title string) error {
	return c.Do("PATCH", fmt.Sprintf("/repos/%s/pulls/%d", repo, n), map[string]any{"title": title}, nil)
}

// Create opens a pull request.
func (c *Client) Create(repo, head, base, title, body string) (*PR, error) {
	var pr PR
	return &pr, c.Do("POST", fmt.Sprintf("/repos/%s/pulls", repo), map[string]any{
		"head": head, "base": base, "title": title, "body": body,
	}, &pr)
}

// RerunJob reruns a finished job and the jobs that depend on it; id is its API id,
// not its place in the run. Forgejo refuses a job that hasn't finished.
func (c *Client) RerunJob(repo string, id int64) error {
	return c.Do("POST", fmt.Sprintf("/repos/%s/actions/jobs/%d/rerun", repo, id), nil, nil)
}

// Raw reads path (relative to /api/v1) as bytes, for an endpoint that answers with a
// file rather than JSON.
func (c *Client) Raw(path string) ([]byte, error) {
	req, err := http.NewRequest("GET", c.Base+path, nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Authorization", "token "+c.Token)
	resp, err := c.HTTP.Do(req)
	if err != nil {
		return nil, fmt.Errorf("%w: %w", ErrUnreachable, err)
	}
	defer resp.Body.Close()
	switch {
	case resp.StatusCode == http.StatusNotFound:
		return nil, fmt.Errorf("GET %s: %w", path, ErrNotFound)
	case resp.StatusCode/100 != 2:
		msg, _ := io.ReadAll(io.LimitReader(resp.Body, 400))
		return nil, fmt.Errorf("GET %s: %s %s", path, resp.Status, strings.TrimSpace(string(msg)))
	}
	return io.ReadAll(resp.Body)
}
