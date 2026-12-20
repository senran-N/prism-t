package server

import (
	"context"
	"encoding/json"
	"errors"
	"net/http/httptest"
	"testing"
	"time"
)

func TestSlowJobSubscriberAndPollingSeeSameLatestState(t *testing.T) {
	m := newJobManager()
	changes, unsubscribe := m.Subscribe()
	defer unsubscribe()
	job := m.Start("test", "", 100, nil)
	for i := 1; i <= 100; i++ {
		m.MarkDownloaded(job.ID, i, 100, "page")
	}
	if len(changes) != 1 {
		t.Fatal("unread snapshots accumulated")
	}
	<-changes
	first := m.snapshot()
	if first.Active == nil || first.Active.DownloadedUnits != 100 {
		t.Fatalf("stale feed: %+v", first)
	}
	m.Finish(job.ID, 42, []int64{1, 2}, nil)
	<-changes
	feed := m.snapshot()
	if feed.Version <= first.Version || feed.Active != nil || feed.Jobs[0].Status != "completed" {
		t.Fatalf("missing completion: %+v", feed)
	}
	m.Finish(job.ID, 0, nil, context.Canceled)
	m.RecordUnitError(job.ID, 0, "page", errors.New("late failure"))
	m.SeedUnits(job.ID, []string{"late"})
	m.SetSourceKind(job.ID, "late")
	if len(changes) != 0 {
		t.Fatal("terminal state changed")
	}
	feed.Jobs[0].PageIDs[0] = 999
	w := httptest.NewRecorder()
	(&Server{jobs: m}).handleListJobs(w, httptest.NewRequest("GET", "/api/v1/jobs", nil))
	var polled jobFeed
	if err := json.Unmarshal(w.Body.Bytes(), &polled); err != nil || polled.Version != feed.Version || polled.Jobs[0].PageIDs[0] != 1 {
		t.Fatalf("poll: %v %s", err, w.Body)
	}
}

func TestLongJobSurvivesHistoryRotation(t *testing.T) {
	m := newJobManager()
	long := m.Start("slow", "", 1, nil)
	for range 100 {
		job := m.Start("fast", "", 1, nil)
		m.Finish(job.ID, 0, nil, nil)
	}
	if len(m.order) > 50 || len(m.jobs) > 50 {
		t.Fatal("completed history grew beyond limit")
	}
	if feed := m.snapshot(); feed.Active == nil || feed.Active.ID != long.ID {
		t.Fatal("lost active job")
	}
}

func TestCancelCallbackCanReadJob(t *testing.T) {
	m := newJobManager()
	done := make(chan bool, 1)
	var id string
	id = m.Start("slow", "", 1, func() { snap, _ := m.Get(id); done <- snap.CancelRequested }).ID
	go m.Cancel(id)
	select {
	case canceled := <-done:
		if !canceled {
			t.Fatal("cancellation not visible")
		}
	case <-time.After(2 * time.Second):
		t.Fatal("cancel deadlocked")
	}
}
