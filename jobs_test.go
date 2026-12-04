package forgejo

import (
	"net/http"
	"net/http/httptest"
	"reflect"
	"testing"
)

// A job's outputs, as Forgejo gives them on its job object (FORGEJO-75): what a job says it
// delivered is its `delivered` output (SO-4). A job without them, a Forgejo from before
// them included, reads as none.
func TestJobsCarryTheirOutputs(t *testing.T) {
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/repos/o/r/actions/runs/900/jobs":
			w.Write([]byte(`[
				{"id":1,"name":"deliver","status":"success","task_id":11,"outputs":{"delivered":"published v1.2.3","note":"a\nb"}},
				{"id":2,"name":"check","status":"success","task_id":12,"outputs":{}},
				{"id":3,"name":"later","status":"waiting","task_id":0,"outputs":null},
				{"id":4,"name":"old forgejo","status":"success","task_id":14}]`))
		case "/repos/o/r/actions/jobs/1":
			w.Write([]byte(`{"id":1,"name":"deliver","status":"success","outputs":{"delivered":"applied"},"steps":[]}`))
		default:
			t.Errorf("read %q", r.URL.Path)
			w.WriteHeader(404)
		}
	}))
	defer server.Close()
	c := &Client{Base: server.URL, HTTP: server.Client()}
	jobs, err := c.Jobs("o/r", 900)
	if err != nil || len(jobs) != 4 {
		t.Fatalf("jobs %+v %v", jobs, err)
	}
	if want := map[string]string{"delivered": "published v1.2.3", "note": "a\nb"}; !reflect.DeepEqual(jobs[0].Outputs, want) {
		t.Fatalf("outputs %q", jobs[0].Outputs)
	}
	for _, j := range jobs[1:] {
		if len(j.Outputs) != 0 || j.Outputs["delivered"] != "" {
			t.Fatalf("job %d has outputs %q", j.ID, j.Outputs)
		}
	}
	job, err := c.Job("o/r", 1)
	if err != nil || job.Outputs["delivered"] != "applied" {
		t.Fatalf("job %+v %v", job, err)
	}
}
