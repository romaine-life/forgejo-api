package forgejo

import (
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"sync"
	"testing"
)

// A repository that moved (a transfer to the ordos organization, a rename) answers its old
// address with a 301. A write through it is refused before anything follows it, so it never
// becomes the GET Go's client would send, which answers 2xx and writes nothing; a read still
// follows it (MQ-25, ORD-23).
func TestAWriteThroughAMovedRepositoryIsRefusedAndAReadFollows(t *testing.T) {
	var mu sync.Mutex
	var seen []string
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		mu.Lock()
		seen = append(seen, r.Method+" "+r.URL.Path)
		mu.Unlock()
		if strings.HasPrefix(r.URL.Path, "/repos/romaine-life/x/") {
			http.Redirect(w, r, strings.Replace(r.URL.Path, "/romaine-life/x/", "/ordos/x/", 1), http.StatusMovedPermanently)
			return
		}
		w.Header().Set("Content-Type", "application/json")
		w.Write([]byte(`{"number":7}`))
	}))
	defer server.Close()
	c := &Client{Base: server.URL, Token: "t", HTTP: server.Client()}

	err := c.Do("POST", "/repos/romaine-life/x/pulls/7/merge", map[string]string{"Do": "squash"}, nil)
	if !errors.Is(err, ErrRedirected) || !strings.Contains(err.Error(), "/repos/ordos/x/pulls/7/merge") {
		t.Fatalf("a write through the old address: %v, want ErrRedirected naming the new address", err)
	}
	if len(seen) != 1 || seen[0] != "POST /repos/romaine-life/x/pulls/7/merge" {
		t.Fatalf("the server saw %q, want only the refused POST", seen)
	}

	var pr PR
	if err := c.Get("/repos/romaine-life/x/pulls/7", &pr); err != nil || pr.Number != 7 {
		t.Fatalf("a read through the old address: %v, %+v; want it followed", err, pr)
	}
}
