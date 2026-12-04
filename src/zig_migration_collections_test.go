//go:build cgo && (linux || (darwin && !amd64))

package kvlite

import (
	"bytes"
	"context"
	"fmt"
	"os"
	"testing"
	"time"
)

// This verifies Go's logical core over migrated Zig raw storage. It does not
// claim Zig's C ABI implements collections or codecs.
func TestZigMigrationCollectionsViaGoCore(t *testing.T) {
	libraryPath := os.Getenv("KVLITE_ZIG_LIBRARY")
	databasePath := os.Getenv("KVLITE_MIGRATED_ZIG_DB")
	if libraryPath == "" || databasePath == "" {
		t.Skip("set KVLITE_ZIG_LIBRARY and KVLITE_MIGRATED_ZIG_DB")
	}
	library, err := openModuleSharedLibrary(libraryPath)
	if err != nil {
		t.Fatal(err)
	}
	handle, err := library.open(databasePath, "lmdb")
	if err != nil {
		library.unload()
		t.Fatal(err)
	}
	db, err := OpenWithEngine(&moduleDriverEngine{library: library, handle: handle}, Backend("lmdb"))
	if err != nil {
		t.Fatal(err)
	}
	defer db.Close()

	ctx := context.Background()
	var user map[string]string
	if err := db.Get(ctx, "user", &user); err != nil || user["name"] != "Ada" {
		t.Fatalf("json scalar = %#v, %v", user, err)
	}
	stored, err := db.GetStoredValue(ctx, "user")
	if err != nil || stored.Codec != "json" ||
		stored.ExpiresAt <= time.Now().Add(23*time.Hour).UnixNano() ||
		stored.ExpiresAt >= time.Now().Add(25*time.Hour).UnixNano() {
		t.Fatalf("json codec = %#v, %v", stored, err)
	}
	binary, err := db.GetBytes(ctx, string([]byte{0xff, 0}))
	if err != nil || !bytes.Equal(binary, []byte{0, 1, 0xff}) {
		t.Fatalf("binary scalar = %v, %v", binary, err)
	}
	stored, err = db.GetStoredValue(ctx, string([]byte{0xff, 0}))
	if err != nil || stored.Codec != "bytes" {
		t.Fatalf("bytes codec = %#v, %v", stored, err)
	}
	var fields map[string]string
	if err := db.HGetAll(ctx, "profile", &fields); err != nil || fields["name"] != "Ada" || len(fields) != 1 {
		t.Fatalf("hash = %#v, %v", fields, err)
	}
	members, err := db.SMembers(ctx, "roles")
	if err != nil || fmt.Sprint(members) != "[ admin]" {
		t.Fatalf("set = %q, %v", members, err)
	}
	var items []string
	if err := db.LRange(ctx, "queue", 0, -1, &items); err != nil || fmt.Sprint(items) != "[first second]" {
		t.Fatalf("list = %q, %v", items, err)
	}
}
