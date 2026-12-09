package main

// The view's events (tapi_1_1 and newer): tcode.go's Event (shared with the other Go plugins) has no
// fields for them, so they are read here from the same connection.

import (
	"encoding/json"
)

// ViewEvent is one event of a subscribed connection, with a view's fields.
type ViewEvent struct {
	Event  string `json:"event"`
	Plugin string `json:"plugin"`
	ID     string `json:"id"`
	Link   string `json:"link"`
	Line   int    `json:"line"`
	Text   string `json:"text"`
}

// ViewEvents subscribes t and calls handle for each event until handle says to stop or t-code goes away.
func ViewEvents(t *Tcode, handle func(ViewEvent) bool) error {
	if _, err := t.Request("subscribe", ""); err != nil {
		return err
	}
	for {
		line, err := t.r.ReadString('\n')
		if err != nil {
			return nil
		}
		var e ViewEvent
		if json.Unmarshal([]byte(line), &e) == nil && !handle(e) {
			return nil
		}
	}
}
