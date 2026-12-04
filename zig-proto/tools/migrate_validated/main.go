//go:build kvlite_migration_tool

// Validated offline Go-LMDB -> isolated Zig-LMDB migration.
// Run with no active writers; the source directory remains a rollback copy.
package main

import (
	"context"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"

	_ "github.com/webong/kvlite/extensions/lmdb"
	"kvlite"
)

func main() {
	if len(os.Args) != 6 {
		fmt.Fprintln(os.Stderr, "usage: migrate_validated <migrate_raw> <Go LMDB bundle> <Zig library> <source DB> <new destination DB>")
		os.Exit(2)
	}
	if err := migrate(os.Args[1:]); err != nil {
		fmt.Fprintln(os.Stderr, "migration validation:", err)
		os.Exit(1)
	}
}

func migrate(args []string) error {
	source := args[3]
	manifest, err := os.Stat(filepath.Join(source, "KVLITE-MANIFEST.json"))
	if err != nil || !manifest.Mode().IsRegular() {
		return fmt.Errorf("source is not an existing Go-host KVLite directory")
	}
	db, err := kvlite.Open(source, kvlite.WithDriver("lmdb"))
	if err != nil {
		return err
	}
	// Export uses Go's logical record validation, including type collisions,
	// codec names, list items, and collection expiry metadata. The raw copier
	// separately checks every stored record, including expired ones that Export
	// intentionally omits. Export never decodes user-provided codec payloads.
	exportErr := db.Export(context.Background(), io.Discard)
	closeErr := db.Close()
	if exportErr != nil {
		return fmt.Errorf("Go logical export preflight: %w", exportErr)
	}
	if closeErr != nil {
		return closeErr
	}
	command := exec.Command(args[0], args[1:]...)
	command.Stdout, command.Stderr = os.Stdout, os.Stderr
	return command.Run()
}
