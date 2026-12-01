package forgejo

import (
	"fmt"
	"io"
	"net/http"
	"net/url"
	"strings"
	"time"
)

// What strip-owner reads and starts to follow a merged PR to delivered (AHT-69).

// Release is one of a repo's releases; Commit is the commit it was cut at.
type Release struct {
	Tag     string `json:"tag_name"`
	Commit  string `json:"target_commitish"`
	Draft   bool   `json:"draft"`
	Created string `json:"created_at"`
	HTMLURL string `json:"html_url"`
}

// Tag is one of a repo's git tags and the commit it names.
type Tag struct {
	Name   string `json:"name"`
	Commit struct {
		SHA string `json:"sha"`
	} `json:"commit"`
}

// Tags lists a repo's newest 50 tags, newest commit first.
func (c *Client) Tags(repo string) ([]Tag, error) {
	var list []Tag
	return list, c.Get("/repos/"+repo+"/tags?limit=50", &list)
}

// BlocksOutdated says branch's protection rule refuses to merge a PR behind it.
func (c *Client) BlocksOutdated(repo, branch string) (bool, error) {
	var rules []struct {
		Rule     string `json:"rule_name"`
		Branch   string `json:"branch_name"`
		Outdated bool   `json:"block_on_outdated_branch"`
	}
	if err := c.Get("/repos/"+repo+"/branch_protections", &rules); err != nil {
		return false, err
	}
	for _, r := range rules {
		if r.Rule == branch || r.Branch == branch {
			return r.Outdated, nil
		}
	}
	return false, nil
}

// Releases lists a repo's newest releases, drafts included, newest first.
func (c *Client) Releases(repo string) ([]Release, error) {
	var list []Release
	return list, c.Get("/repos/"+repo+"/releases?limit=10", &list)
}

// Contains says whether ref's history holds sha, among its newest 50 commits.
func (c *Client) Contains(repo, ref, sha string) (bool, error) {
	var commits []struct {
		SHA string `json:"sha"`
	}
	if err := c.Get("/repos/"+repo+"/commits?limit=50&stat=false&files=false&verification=false&sha="+url.QueryEscape(ref), &commits); err != nil {
		return false, err
	}
	for _, commit := range commits {
		if commit.SHA == sha {
			return true, nil
		}
	}
	return false, nil
}

// Commit is one commit and the commits it was made on, whose own parents a listing
// leaves out.
type Commit struct {
	SHA     string   `json:"sha"`
	Parents []Commit `json:"parents"`
}

// After lists the commits on ref that sha's history lacks, newest first: what ref has
// gained since sha, when ref holds it.
func (c *Client) After(repo, ref, sha string) ([]Commit, error) {
	var out []Commit
	for page := 1; ; page++ {
		var list []Commit
		if err := c.Get(fmt.Sprintf("/repos/%s/commits?sha=%s&not=%s&limit=50&page=%d&stat=false&files=false&verification=false",
			repo, url.QueryEscape(ref), url.QueryEscape(sha), page), &list); err != nil {
			return nil, err
		}
		out = append(out, list...)
		if len(list) < 50 {
			return out, nil
		}
	}
}

// File reads a file at ref; ErrNotFound when it isn't there.
func (c *Client) File(repo, ref, path string) ([]byte, error) {
	return c.download(c.Base+"/repos/"+repo+"/raw/"+path+"?ref="+url.QueryEscape(ref), path+" at "+ref+" in "+repo)
}

// ReleaseFile reads a file published with release tag; ErrNotFound when it has none so
// named.
func (c *Client) ReleaseFile(repo, tag, name string) ([]byte, error) {
	site := strings.TrimSuffix(c.Base, "/api/v1")
	return c.download(site+"/"+repo+"/releases/download/"+url.PathEscape(tag)+"/"+url.PathEscape(name), name+" of "+repo+" "+tag)
}

// download reads what link serves, up to 1 MiB; what names it in an error.
func (c *Client) download(link, what string) ([]byte, error) {
	req, err := http.NewRequest("GET", link, nil)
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
		return nil, fmt.Errorf("%s: %w", what, ErrNotFound)
	case resp.StatusCode/100 != 2:
		return nil, fmt.Errorf("%s: %s", what, resp.Status)
	}
	return io.ReadAll(io.LimitReader(resp.Body, 1<<20))
}

// Repo is one of an owner's repos, with its topics.
type Repo struct {
	FullName string   `json:"full_name"`
	Archived bool     `json:"archived"`
	Topics   []string `json:"topics"`
}

// Repos lists an owner's repos that aren't archived, each with its topics.
func (c *Client) Repos(owner string) ([]Repo, error) {
	var out []Repo
	for page := 1; ; page++ {
		var list []Repo
		if err := c.Get(fmt.Sprintf("/orgs/%s/repos?limit=50&page=%d", owner, page), &list); err != nil {
			return nil, err
		}
		for _, r := range list {
			if !r.Archived {
				out = append(out, r)
			}
		}
		if len(list) < 50 {
			return out, nil
		}
	}
}

// Topics is a repo's topics; ErrNotFound when Forgejo has no such repo.
func (c *Client) Topics(repo string) ([]string, error) {
	var r struct {
		Topics []string `json:"topics"`
	}
	return r.Topics, c.Get("/repos/"+repo+"/topics?limit=50", &r)
}

// CommitInfo is one commit as Forgejo shows it: its message, when it was committed and
// its page.
type CommitInfo struct {
	SHA     string `json:"sha"`
	HTMLURL string `json:"html_url"`
	Commit  struct {
		Message   string `json:"message"`
		Committer struct {
			Date string `json:"date"`
		} `json:"committer"`
	} `json:"commit"`
}

// CommitOf reads a commit in repo.
func (c *Client) CommitOf(repo, sha string) (CommitInfo, error) {
	var out CommitInfo
	return out, c.Get("/repos/"+repo+"/git/commits/"+url.PathEscape(sha)+"?stat=false&files=false&verification=false", &out)
}

// DefaultBranch is the branch a repo releases from.
func (c *Client) DefaultBranch(repo string) (string, error) {
	var r struct {
		DefaultBranch string `json:"default_branch"`
	}
	return r.DefaultBranch, c.Get("/repos/"+repo, &r)
}

// Dispatch starts a workflow on ref.
func (c *Client) Dispatch(repo, workflow, ref string) error {
	return c.Do("POST", "/repos/"+repo+"/actions/workflows/"+workflow+"/dispatches", map[string]string{"ref": ref}, nil)
}

// Rerun runs every job of a finished run again, on the run's own commit; id is its API
// id, not its number. Forgejo refuses a run that hasn't finished.
func (c *Client) Rerun(repo string, id int64) error {
	return c.Do("POST", fmt.Sprintf("/repos/%s/actions/runs/%d/rerun", repo, id), nil, nil)
}

// Cancel ends a run and every job of it still waiting or running.
func (c *Client) Cancel(repo string, id int64) error {
	return c.Do("POST", fmt.Sprintf("/repos/%s/actions/runs/%d/cancel", repo, id), nil, nil)
}

// WorkflowRun is one run of a workflow.
type WorkflowRun struct {
	ID       int64  `json:"id"` // what the run knows itself by: github.run_id
	Workflow string `json:"workflow_id"`
	Status   string `json:"status"`
	Created  string `json:"created"`
	HTMLURL  string `json:"html_url"`
}

// Runs lists a workflow's runs created at or after since, newest first.
func (c *Client) Runs(repo, workflow string, since time.Time) ([]WorkflowRun, error) {
	var page struct {
		Runs []WorkflowRun `json:"workflow_runs"`
	}
	if err := c.Get("/repos/"+repo+"/actions/runs?limit=20", &page); err != nil {
		return nil, err
	}
	var out []WorkflowRun
	for _, r := range page.Runs {
		created, err := time.Parse(time.RFC3339, r.Created)
		if err == nil && r.Workflow == workflow && !created.Before(since) {
			out = append(out, r)
		}
	}
	return out, nil
}

// Unix reads one of Forgejo's times, 0 when it has none.
func Unix(s string) int64 {
	t, err := time.Parse(time.RFC3339, strings.TrimSpace(s))
	if err != nil {
		return 0
	}
	return t.Unix()
}

// Workflows lists the workflow files in a repo's .forgejo/workflows at ref.
func (c *Client) Workflows(repo, ref string) ([]string, error) {
	var list []struct {
		Name string `json:"name"`
		Type string `json:"type"`
	}
	if err := c.Get("/repos/"+repo+"/contents/.forgejo/workflows?ref="+url.QueryEscape(ref), &list); err != nil {
		return nil, err
	}
	var out []string
	for _, f := range list {
		if f.Type == "file" && (strings.HasSuffix(f.Name, ".yml") || strings.HasSuffix(f.Name, ".yaml")) {
			out = append(out, f.Name)
		}
	}
	return out, nil
}
