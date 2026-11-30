package forgejo

import (
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"
)

func TestJobLogReadsAsARunningJobGrows(t *testing.T) {
	var gotRange, gotPath string
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		gotRange, gotPath = r.Header.Get("Range"), r.URL.RequestURI()
		if r.Header.Get("Authorization") != "token t" {
			t.Errorf("signed in as %q", r.Header.Get("Authorization"))
		}
		if gotRange == "bytes=100-" {
			w.WriteHeader(http.StatusRequestedRangeNotSatisfiable)
			return
		}
		fmt.Fprint(w, "lines\n")
	}))
	defer server.Close()
	c := &Client{Base: server.URL, Token: "t", HTTP: server.Client()}
	if got, err := c.JobLog("o/r", 7, 0); err != nil || string(got) != "lines\n" || gotRange != "" || gotPath != "/repos/o/r/actions/jobs/7/logs" {
		t.Errorf("from the start: %q %v, range %q at %s", got, err, gotRange, gotPath)
	}
	if got, err := c.JobLog("o/r", 7, 100); err != nil || len(got) != 0 {
		t.Errorf("nothing new is no bytes, not an error: %q %v", got, err)
	}
	if got, err := c.StepLog("o/r", 7, 6); err != nil || string(got) != "lines\n" || gotPath != "/repos/o/r/actions/jobs/7/logs?step=6" {
		t.Errorf("a step: %q %v at %s", got, err, gotPath)
	}
	// A rerun keeps each attempt's log; one is read by its number.
	if got, err := c.AttemptLog("o/r", 7, 1, -1); err != nil || string(got) != "lines\n" || gotPath != "/repos/o/r/actions/jobs/7/logs?attempt=1" {
		t.Errorf("an attempt: %q %v at %s", got, err, gotPath)
	}
	if _, err := c.AttemptLog("o/r", 7, 2, 6); err != nil || gotPath != "/repos/o/r/actions/jobs/7/logs?attempt=2&step=6" {
		t.Errorf("an attempt's step: %v at %s", err, gotPath)
	}
}

func TestJobLogTellsNoLogFromAFailedRead(t *testing.T) {
	for _, tc := range []struct {
		status int
		body   string
		noLog  bool
		says   string
	}{
		{404, `{"message":"job has not been executed yet"}`, true, "job has not been executed yet"},
		{404, `{"message":"logs have expired"}`, true, "logs have expired"},
		{500, `{"message":"open logs for task 4357: dbfs open \"actions_log/\": file does not exist"}`, true, "no log: Forgejo never stored one for it"},
		{500, `{"message":"database is down"}`, false, "database is down"},
		{403, `{"message":"token lacks scope"}`, false, "token lacks scope"},
	} {
		server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, _ *http.Request) {
			w.WriteHeader(tc.status)
			fmt.Fprint(w, tc.body)
		}))
		c := &Client{Base: server.URL, HTTP: server.Client()}
		_, err := c.JobLog("o/r", 7, 0)
		server.Close()
		if err == nil || errors.Is(err, ErrNoLog) != tc.noLog || !strings.Contains(err.Error(), tc.says) || strings.Contains(err.Error(), "dbfs") {
			t.Errorf("%d %s: %v", tc.status, tc.body, err)
		}
	}
}
