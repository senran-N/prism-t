package apperr

import (
	"fmt"
	"testing"
)

func TestMessageSafeForUIAndLogs(t *testing.T) {
	s := "uv: https://user:p%40ss@mirror.example:8443/packages/a.whl?signature=secret#fragment failed, Authorization: Bearer abc.def"
	want := "uv: https://mirror.example:8443/packages/a.whl failed, Authorization: Bearer [redacted]"
	e := New(502, "upstream_error", s)
	if got := From(fmt.Errorf("installing engine: %w", e), 500); got.Message != want || got.Code != "upstream_error" || got.Status != 502 {
		t.Fatalf("unexpected public error %+v", got)
	}
}
