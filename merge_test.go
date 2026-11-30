package forgejo

import (
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"testing"
)

func TestMergeBindsTheCheckedHeadAndRefusesAConcurrentPush(t *testing.T) {
	actual := "new-head"
	merged := false
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		var input map[string]any
		if json.NewDecoder(r.Body).Decode(&input) != nil {
			t.Fatal("invalid merge body")
		}
		if _, scheduled := input["merge_when_checks_succeed"]; scheduled {
			t.Fatal("a scheduled merge ignores the head and waits for an event that may never come")
		}
		if input["head_commit_id"] != actual {
			w.WriteHeader(409)
			return
		}
		merged = true
		w.WriteHeader(204)
	}))
	defer server.Close()
	c := &Client{Base: server.URL, HTTP: server.Client()}
	if err := c.Merge("o/r", 1, "old-head", false); err == nil || merged {
		t.Fatal("a new unchecked head was merged")
	}
	if err := c.Merge("o/r", 1, actual, false); err != nil || !merged {
		t.Fatal("verified head was not sent to the merge API")
	}
}

func TestMergeNamesARefusalToTryLater(t *testing.T) {
	message := "Please try again later"
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.WriteHeader(405)
		json.NewEncoder(w).Encode(map[string]string{"message": message})
	}))
	defer server.Close()
	c := &Client{Base: server.URL, HTTP: server.Client()}
	if err := c.Merge("o/r", 1, "head", false); !errors.Is(err, ErrTryLater) {
		t.Fatalf("got %v", err)
	}
	message = "Not all required status checks successful"
	if err := c.Merge("o/r", 1, "head", false); err == nil || errors.Is(err, ErrTryLater) {
		t.Fatalf("a lasting refusal read as a passing one: %v", err)
	}
}

func TestNoAnswerIsUnreachable(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { w.WriteHeader(502) }))
	c := &Client{Base: server.URL, HTTP: server.Client()}
	if err := c.Get("/x", nil); !errors.Is(err, ErrUnreachable) {
		t.Fatalf("a 502 from the proxy: %v", err)
	}
	server.Close()
	if err := c.Get("/x", nil); !errors.Is(err, ErrUnreachable) {
		t.Fatalf("no connection: %v", err)
	}
}
