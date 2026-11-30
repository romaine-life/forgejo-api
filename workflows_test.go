package forgejo

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestHasWorkflowsLooksInEveryFolderForgejoRuns(t *testing.T) {
	for _, tc := range []struct {
		name string
		dirs map[string]string // folder to its listing; absent is a 404
		want bool
	}{
		{"none", nil, false},
		{"forgejo", map[string]string{".forgejo/workflows": `[{"name":"ci.yml"}]`}, true},
		{"gitea", map[string]string{".gitea/workflows": `[{"name":"ci.yaml"}]`}, true},
		{"github", map[string]string{".github/workflows": `[{"name":"ci.yml"}]`}, true},
		{"not a workflow", map[string]string{".forgejo/workflows": `[{"name":"README.md"}]`}, false},
	} {
		t.Run(tc.name, func(t *testing.T) {
			server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				if r.URL.Query().Get("ref") != "abc" {
					t.Errorf("read at %q", r.URL.RawQuery)
				}
				body, ok := tc.dirs[strings.TrimPrefix(r.URL.Path, "/repos/o/r/contents/")]
				if !ok {
					w.WriteHeader(404)
					return
				}
				w.Write([]byte(body))
			}))
			defer server.Close()
			c := &Client{Base: server.URL, HTTP: server.Client()}
			if got, err := c.HasWorkflows("o/r", "abc"); err != nil || got != tc.want {
				t.Fatalf("got %t %v", got, err)
			}
		})
	}
}

func TestRunFindsARunByItsNumber(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path != "/repos/o/r/actions/runs" {
			t.Errorf("read %q", r.URL.Path)
		}
		if r.URL.Query().Get("run_number") == "257" {
			w.Write([]byte(`{"workflow_runs":[{"status":"failure"}]}`))
			return
		}
		w.Write([]byte(`{"workflow_runs":[]}`))
	}))
	defer server.Close()
	c := &Client{Base: server.URL, HTTP: server.Client()}
	if got, err := c.Run("o/r", 257); err != nil || got.Status != "failure" {
		t.Fatalf("got %+v %v", got, err)
	}
	if got, err := c.Run("o/r", 258); err != nil || got.ID != 0 {
		t.Fatalf("no such run: got %+v %v", got, err)
	}
}

func TestHasWorkflowsReportsAFailedRead(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(500) }))
	defer server.Close()
	c := &Client{Base: server.URL, HTTP: server.Client()}
	if _, err := c.HasWorkflows("o/r", "abc"); err == nil {
		t.Fatal("a 500 read as no workflows")
	}
}
