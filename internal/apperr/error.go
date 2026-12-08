// Package apperr defines the public failure shared by the daemon and its clients.
package apperr

import (
	"context"
	"database/sql"
	"errors"
	"net"
	"net/http"
	"net/url"
	"regexp"
)

type Error struct {
	Status  int    `json:"-"`
	Code    string `json:"code"`
	Message string `json:"error"`
	cause   error
}

func (e *Error) Error() string { return e.Message }
func (e *Error) Unwrap() error { return e.cause }

func New(status int, code, message string) *Error {
	if code == "" {
		code = statusCode(status)
	}
	return &Error{Status: status, Code: code, Message: SafeMessage(message)}
}

var diagnosticURL = regexp.MustCompile(`(?i)(?:https?|socks5h?)://[^\s<>"'\x1b]+`)
var authValue = regexp.MustCompile(`(?i)\b(Bearer|Basic)[ \t]+[A-Za-z0-9._~+/=-]+`)

// SafeMessage removes URL credentials and signed query strings from tool diagnostics.
func SafeMessage(message string) string {
	message = diagnosticURL.ReplaceAllStringFunc(message, func(s string) string {
		u, err := url.Parse(s)
		if err != nil {
			return "[redacted URL]"
		}
		u.User, u.RawQuery, u.Fragment, u.RawFragment, u.ForceQuery = nil, "", "", "", false
		return u.String()
	})
	return authValue.ReplaceAllString(message, "$1 [redacted]")
}

func Wrap(status int, code, message string, cause error) *Error {
	e := New(status, code, message)
	e.cause = cause
	return e
}

// From preserves classified causes through context added by intermediate layers.
func From(err error, fallback int) *Error {
	var known *Error
	var network net.Error
	switch {
	case errors.As(err, &known):
		return known
	case errors.Is(err, context.Canceled):
		return New(http.StatusRequestTimeout, "canceled", "operation canceled")
	case errors.Is(err, context.DeadlineExceeded), errors.As(err, &network) && network.Timeout():
		return New(http.StatusGatewayTimeout, "timeout", "the operation timed out")
	case errors.Is(err, sql.ErrNoRows):
		return New(http.StatusNotFound, "not_found", "record not found")
	default:
		return New(fallback, "", err.Error())
	}
}

func statusCode(status int) string {
	switch status {
	case 400, 422:
		return "invalid_request"
	case 401:
		return "unauthorized"
	case 403:
		return "forbidden"
	case 404:
		return "not_found"
	case 405:
		return "method_not_allowed"
	case 409, 412:
		return "conflict"
	case 408, 504:
		return "timeout"
	case 413:
		return "payload_too_large"
	case 429:
		return "rate_limited"
	case 502:
		return "upstream_error"
	case 503:
		return "unavailable"
	default:
		return "internal_error"
	}
}
