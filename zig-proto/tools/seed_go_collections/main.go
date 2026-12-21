//go:build kvlite_migration_tool

// Seed a real Go-host LMDB database for cross-host migration tests.
package main

import (
	"context"
	"fmt"
	"os"
	"time"

	_ "github.com/webong/kvlite/extensions/lmdb"
	"kvlite"
)

func main() {
	if len(os.Args) != 2 {
		fmt.Fprintln(os.Stderr, "usage: seed_go_collections <new Go LMDB directory>")
		os.Exit(2)
	}
	db, err := kvlite.Open(os.Args[1], kvlite.WithDriver("lmdb"))
	if err != nil {
		panic(err)
	}
	ctx := context.Background()
	must := func(err error) {
		if err != nil {
			panic(err)
		}
	}
	must(db.Put(ctx, "user", map[string]string{"name": "Ada"}, kvlite.TTL(24*time.Hour))) // json codec + expiry
	must(db.PutBytes(ctx, string([]byte{0xff, 0}), []byte{0, 1, 0xff}))                   // bytes codec
	must(db.PutStoredValue(ctx, "opaque", "custom-codec", []byte{9, 8, 7}))
	must(db.HSet(ctx, "profile", "name", "Ada", kvlite.TTL(24*time.Hour)))
	_, err = db.SAdd(ctx, "roles", "admin", "")
	must(err)
	_, err = db.RPush(ctx, "queue", "first", "second")
	must(err)
	must(db.Close())
}
