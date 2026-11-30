package forgejo

import (
	"fmt"
	"io"
	"net/http"
	"net/url"
)

// What the strip's CI load reads (AGT-43): the jobs waiting and running in each
// organization the token's user is in, and the PRs in merge-queue's line. The admin view
// of every job needs a token with the read:admin scope, which the sign-in git holds has
// not; the home's CI repos all belong to organizations (romaine-life, nelsong6).

// RunnerJob is a job Forgejo has waiting for a runner or running on one, as
// /orgs/{org}/actions/runners/jobs lists it.
type RunnerJob struct {
	ID      int64    `json:"id"`
	Name    string   `json:"name"`
	Status  string   `json:"status"` // waiting or running
	RunsOn  []string `json:"runs_on"`
	HTMLURL string   `json:"html_url"`
	// Needs names the jobs it waits on.
	Needs []string `json:"needs"`
}

// Orgs names the organizations the token's user is in.
func (c *Client) Orgs() ([]string, error) {
	orgs, err := pages[struct {
		Name string `json:"username"`
	}](c, "/user/orgs")
	var names []string
	for _, o := range orgs {
		names = append(names, o.Name)
	}
	return names, err
}

// RunnerJobs lists the org's jobs waiting and running. Forgejo answers with every one,
// unpaged, and null for none.
func (c *Client) RunnerJobs(org string) ([]RunnerJob, error) {
	var jobs []RunnerJob
	return jobs, c.Get("/orgs/"+url.PathEscape(org)+"/actions/runners/jobs", &jobs)
}

// Issue is a pull request as the issue search lists it.
type Issue struct {
	Number     int    `json:"number"`
	Title      string `json:"title"`
	HTMLURL    string `json:"html_url"`
	Repository struct {
		FullName string `json:"full_name"`
	} `json:"repository"`
	PullRequest struct {
		Draft bool `json:"draft"`
	} `json:"pull_request"`
}

// QueuedPRs lists the open pull requests carrying merge-queue's label, in every repo the
// token's user can see.
func (c *Client) QueuedPRs() ([]Issue, error) {
	return pages[Issue](c, "/repos/issues/search?type=pulls&state=open&labels="+url.QueryEscape(QueueLabel))
}

// QueuedSince is when the queue label was last added to pull request n, which is its
// place in its repo's line, as merge-queue reads it; 0 if the timeline has no such event.
func (c *Client) QueuedSince(repo string, n int) (int64, error) {
	events, err := c.Timeline(repo, n)
	var since int64
	for _, e := range events {
		if e.Type == "label" && e.Body == "1" && e.Label != nil && e.Label.Name == QueueLabel {
			since = max(since, Unix(e.Created))
		}
	}
	return since, err
}

// Runner is a Forgejo Actions runner. Status is idle, active (running a job) or offline.
// A job goes to a runner that has every label the job's runs-on names.
type Runner struct {
	ID          int64    `json:"id"`
	UUID        string   `json:"uuid"`
	Name        string   `json:"name"`
	Status      string   `json:"status"`
	Labels      []string `json:"labels"`
	Description string   `json:"description"`
}

// Runners lists every runner that can take the repo's jobs: its own, its owner's and the
// instance's.
func (c *Client) Runners(repo string) ([]Runner, error) {
	return pages[Runner](c, "/repos/"+repo+"/actions/runners?visible=true")
}

// OrgRunners lists every runner that can take the org's jobs: its own and the instance's.
func (c *Client) OrgRunners(org string) ([]Runner, error) {
	return pages[Runner](c, "/orgs/"+url.PathEscape(org)+"/actions/runners?visible=true")
}

// LogHead is the start of a job's log, up to n bytes, where the runner that took it
// names itself.
func (c *Client) LogHead(repo string, id int64, n int64) ([]byte, error) {
	req, err := http.NewRequest("GET", fmt.Sprintf("%s/repos/%s/actions/jobs/%d/logs", c.Base, repo, id), nil)
	if err != nil {
		return nil, err
	}
	req.Header.Set("Authorization", "token "+c.Token)
	req.Header.Set("Accept", "text/plain")
	req.Header.Set("Range", fmt.Sprintf("bytes=0-%d", n-1))
	resp, err := c.HTTP.Do(req)
	if err != nil {
		return nil, fmt.Errorf("%w: %w", ErrUnreachable, err)
	}
	defer resp.Body.Close()
	if resp.StatusCode/100 != 2 {
		return nil, fmt.Errorf("%w: %s", ErrNoLog, resp.Status)
	}
	return io.ReadAll(io.LimitReader(resp.Body, n))
}
