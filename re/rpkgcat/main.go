// rpkgcat prints game resources from HITMAN 3's archives, the newest patch
// winning. rpkg.go and lz4.go are copied from h3mod.
//
//	rpkgcat <Runtime dir> <path or 16-digit hash>...   resource data to stdout
//	rpkgcat -o <dir> <Runtime dir> <path or hash>...    one file per resource
//	rpkgcat -refs <Runtime dir> <path or hash>          its type and references
package main

import (
	"crypto/md5"
	"encoding/binary"
	"flag"
	"fmt"
	"os"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"
)

// Hash is IOI's resource id: the first 8 bytes of the MD5 of the lowercased
// path, top byte cleared.
func Hash(path string) uint64 {
	sum := md5.Sum([]byte(strings.ToLower(path)))
	return binary.BigEndian.Uint64(sum[:8]) & 0x00FFFFFFFFFFFFFF
}

var chunkName = regexp.MustCompile(`^chunk(\d+)(?:patch(\d+))?\.rpkg$`)

// archives lists the rpkgs in load order: by chunk, base before patches,
// patches by number.
func archives(dir string) ([]string, error) {
	entries, err := os.ReadDir(dir)
	if err != nil {
		return nil, err
	}
	type entry struct {
		path         string
		chunk, patch int
	}
	var list []entry
	for _, e := range entries {
		m := chunkName.FindStringSubmatch(strings.ToLower(e.Name()))
		if m == nil {
			continue
		}
		chunk, _ := strconv.Atoi(m[1])
		patch := -1
		if m[2] != "" {
			patch, _ = strconv.Atoi(m[2])
		}
		list = append(list, entry{filepath.Join(dir, e.Name()), chunk, patch})
	}
	sort.Slice(list, func(i, j int) bool {
		if list[i].chunk != list[j].chunk {
			return list[i].chunk < list[j].chunk
		}
		return list[i].patch < list[j].patch
	})
	paths := make([]string, len(list))
	for i, e := range list {
		paths[i] = e.path
	}
	return paths, nil
}

func parseID(arg string) uint64 {
	if len(arg) == 16 {
		if v, err := strconv.ParseUint(arg, 16, 64); err == nil {
			return v
		}
	}
	return Hash(arg)
}

func main() {
	out := flag.String("o", "", "write each resource to this directory, named by hash and type")
	refs := flag.Bool("refs", false, "print the resource's type and references instead of its data")
	flag.Parse()
	if flag.NArg() < 2 {
		fmt.Fprintln(os.Stderr, "usage: rpkgcat [-o dir | -refs] <Runtime dir> <path or hash>...")
		os.Exit(2)
	}

	wanted := map[uint64]string{}
	for _, arg := range flag.Args()[1:] {
		wanted[parseID(arg)] = arg
	}

	paths, err := archives(flag.Arg(0))
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	found := map[uint64]*Resource{}
	for _, path := range paths {
		res, err := ReadArchive(path)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			continue
		}
		for _, r := range res {
			if _, ok := wanted[r.Hash]; ok {
				found[r.Hash] = r
			}
		}
	}

	failed := false
	for hash, arg := range wanted {
		r := found[hash]
		if r == nil {
			fmt.Fprintf(os.Stderr, "%016X %s: not found\n", hash, arg)
			failed = true
			continue
		}
		if *refs {
			fmt.Printf("%016X %s %s\n", hash, r.Type, arg)
			for _, ref := range r.Refs {
				fmt.Printf("  %016X %02X\n", ref.Hash, ref.Flag)
			}
			continue
		}
		data, err := r.Data()
		if err != nil {
			fmt.Fprintf(os.Stderr, "%016X: %v\n", hash, err)
			failed = true
			continue
		}
		if *out != "" {
			name := filepath.Join(*out, fmt.Sprintf("%016X.%s", hash, r.Type))
			if err := os.WriteFile(name, data, 0o644); err != nil {
				fmt.Fprintln(os.Stderr, err)
				failed = true
			}
			continue
		}
		os.Stdout.Write(data)
	}
	if failed {
		os.Exit(1)
	}
}
