package forgejo

import (
	"fmt"
	"strings"
)

// Labels and timelines: what handing a PR to merge-queue (romaine-life/merge-queue,
// RLMQ-1) reads and writes. A PR carrying the label QueueLabel is in its queue, placed by
// when the label was last added, and merge-queue says where it is, or why it stopped, in
// a commit status on its head with the context QueueContext.
const (
	QueueLabel   = "queue"
	QueueContext = "merge-queue"
)

// Label is a repo's label, or one on a pull request.
type Label struct {
	ID   int64  `json:"id"`
	Name string `json:"name"`
}

// pages reads every page of a list, 50 at a time, until one comes back empty.
func pages[T any](c *Client, path string) ([]T, error) {
	sep := "?"
	if strings.Contains(path, "?") {
		sep = "&"
	}
	var all []T
	for page := 1; ; page++ {
		var got []T
		if err := c.Get(fmt.Sprintf("%s%slimit=50&page=%d", path, sep, page), &got); err != nil {
			return nil, err
		}
		if len(got) == 0 {
			return all, nil
		}
		all = append(all, got...)
	}
}

// Labels lists a repo's own labels.
func (c *Client) Labels(repo string) ([]Label, error) {
	return pages[Label](c, "/repos/"+repo+"/labels")
}

// CreateLabel makes a label in a repo; color is #rrggbb.
func (c *Client) CreateLabel(repo, name, color, description string) (Label, error) {
	var l Label
	return l, c.Do("POST", "/repos/"+repo+"/labels", map[string]string{"name": name, "color": color, "description": description}, &l)
}

// AddLabel puts a label on pull request n.
func (c *Client) AddLabel(repo string, n int, id int64) error {
	return c.Do("POST", fmt.Sprintf("/repos/%s/issues/%d/labels", repo, n), map[string][]int64{"labels": {id}}, nil)
}

// RemoveLabel takes a label off pull request n.
func (c *Client) RemoveLabel(repo string, n int, id int64) error {
	return c.Do("DELETE", fmt.Sprintf("/repos/%s/issues/%d/labels/%d", repo, n, id), nil, nil)
}

// TimelineEvent is one entry of a pull request's timeline. A label event (type "label")
// has a body of "1" when the label was added and "" when it was removed (Forgejo v17,
// models/issues/issue_label.go).
type TimelineEvent struct {
	Type    string `json:"type"`
	Body    string `json:"body"`
	Created string `json:"created_at"`
	Label   *Label `json:"label"`
}

// Timeline is pull request n's timeline, oldest first.
func (c *Client) Timeline(repo string, n int) ([]TimelineEvent, error) {
	return pages[TimelineEvent](c, fmt.Sprintf("/repos/%s/issues/%d/timeline", repo, n))
}
