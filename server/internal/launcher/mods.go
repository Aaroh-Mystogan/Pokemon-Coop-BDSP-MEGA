package launcher

import (
	"bufio"
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"time"
)

// ModsURL is where CI publishes the newest built mod files (the mods-latest
// branch of the public repo): subsdk2 (Mega), subsdk3 (co-op) and manifest.json.
var ModsURL = "https://raw.githubusercontent.com/kshiteesh28/Pokemon-Coop-BDSP-MEGA/mods-latest/"

// modFiles are the files "Install / update mods" puts in Luminescent's exefs.
var modFiles = []string{"subsdk2", "subsdk3"}

// modFolders lists the mod folders for the game, and which of them carry
// each exefs module. Ryujinx only loads one copy of a module, so more than
// one folder with the same module is a problem.
func modFolders(data string) (dirs []string, owners map[string][]string) {
	owners = map[string][]string{}
	modDir := filepath.Join(data, "mods", "contents", BDSPTitleID)
	ents, err := os.ReadDir(modDir)
	if err != nil {
		return nil, owners
	}
	for _, e := range ents {
		if !e.IsDir() {
			continue
		}
		dirs = append(dirs, e.Name())
		for _, f := range modFiles {
			if isFile(filepath.Join(modDir, e.Name(), "exefs", f)) {
				owners[f] = append(owners[f], e.Name())
			}
		}
	}
	return dirs, owners
}

// lumiFolder is the Luminescent Platinum mod folder (it carries subsdk1).
func lumiFolder(data string) string {
	modDir := filepath.Join(data, "mods", "contents", BDSPTitleID)
	ents, _ := os.ReadDir(modDir)
	for _, e := range ents {
		if e.IsDir() && isFile(filepath.Join(modDir, e.Name(), "exefs", "subsdk1")) {
			return filepath.Join(modDir, e.Name())
		}
	}
	return ""
}

type modManifest struct {
	Files map[string]struct {
		Commit string `json:"commit"`
		Branch string `json:"branch"`
		Built  string `json:"built"`
	} `json:"files"`
}

func fetch(client *http.Client, url string, limit int64) ([]byte, error) {
	resp, err := client.Get(url)
	if err != nil {
		return nil, err
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("%s: %s", url, resp.Status)
	}
	return io.ReadAll(io.LimitReader(resp.Body, limit))
}

// installMods downloads the newest subsdk2/subsdk3 and puts them in
// Luminescent's exefs folder. Copies of those modules in other mod folders
// (like an old MegaExtension-Ryujinx) are moved into a coop-backup folder, so
// Ryujinx only sees one. Old files are kept in coop-backup too.
func installMods(data string, logf func(string, ...any)) (string, error) {
	lumi := lumiFolder(data)
	if lumi == "" {
		return "", fmt.Errorf("Install Luminescent Platinum first (a mod folder with exefs\\subsdk1)")
	}
	client := &http.Client{Timeout: 60 * time.Second}

	var man modManifest
	if b, err := fetch(client, ModsURL+"manifest.json", 1<<16); err == nil {
		json.Unmarshal(b, &man)
	}
	files := map[string][]byte{}
	for _, f := range modFiles {
		b, err := fetch(client, ModsURL+f, 16<<20)
		if err != nil {
			return "", fmt.Errorf("Couldn't download %s: %v", f, err)
		}
		if len(b) < 4096 || !bytes.HasPrefix(b, []byte("NSO0")) {
			return "", fmt.Errorf("The downloaded %s isn't a valid mod file", f)
		}
		files[f] = b
	}

	stamp := time.Now().Format("2006-01-02_15-04-05")
	backup := func(modFolder, f string) error {
		src := filepath.Join(modFolder, "exefs", f)
		if !isFile(src) {
			return nil
		}
		dir := filepath.Join(modFolder, "coop-backup", stamp)
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
		return os.Rename(src, filepath.Join(dir, f))
	}

	// Duplicates in other mod folders.
	modDir := filepath.Join(data, "mods", "contents", BDSPTitleID)
	_, owners := modFolders(data)
	for _, f := range modFiles {
		for _, owner := range owners[f] {
			p := filepath.Join(modDir, owner)
			if filepath.Clean(p) == filepath.Clean(lumi) {
				continue
			}
			if err := backup(p, f); err != nil {
				return "", fmt.Errorf("Couldn't move the old %s out of %s: %v", f, owner, err)
			}
			logf("Moved the duplicate %s out of %s (kept in %s\\coop-backup)", f, owner, owner)
		}
	}

	var summary []string
	for _, f := range modFiles {
		if err := backup(lumi, f); err != nil {
			return "", fmt.Errorf("Couldn't back up the old %s: %v", f, err)
		}
		dst := filepath.Join(lumi, "exefs", f)
		if err := os.WriteFile(dst, files[f], 0o644); err != nil {
			return "", fmt.Errorf("Couldn't write %s: %v", dst, err)
		}
		info := man.Files[f]
		label := f
		if info.Commit != "" {
			label = fmt.Sprintf("%s (build %s, %s)", f, short(info.Commit), info.Built)
		}
		summary = append(summary, label)
	}
	msg := "Installed " + strings.Join(summary, " and ") + " into " + filepath.Base(lumi)
	logf("%s", msg)
	return msg, nil
}

func short(s string) string {
	if len(s) > 7 {
		return s[:7]
	}
	return s
}

// ---------------------------------------------------------------- Ryujinx log

// ryujinxLogDirs are where Ryujinx writes its logs: next to Ryujinx.exe
// (normal installs on Windows) or in its data folder.
func ryujinxLogDirs(ryujinxPath, data string) []string {
	var dirs []string
	if ryujinxPath != "" {
		dirs = append(dirs, filepath.Join(filepath.Dir(ryujinxPath), "Logs"))
	}
	dirs = append(dirs, filepath.Join(data, "Logs"))
	if runtime.GOOS == "darwin" {
		// Newer Ryujinx builds on macOS write their logs here instead.
		if home, err := os.UserHomeDir(); err == nil {
			dirs = append(dirs, filepath.Join(home, "Library", "Logs", "Ryujinx"))
		}
	}
	return dirs
}

// coopLogLines returns the co-op client's lines ("[coop] ...") from the
// newest Ryujinx log, and how many seconds ago that log last changed (-1 if
// there's no log). The game can't write files, so its log lives there.
func coopLogLines(ryujinxPath, data string, max int) ([]string, int) {
	var newest string
	var newestTime time.Time
	for _, dir := range ryujinxLogDirs(ryujinxPath, data) {
		ents, _ := os.ReadDir(dir)
		for _, e := range ents {
			if e.IsDir() || !strings.HasSuffix(strings.ToLower(e.Name()), ".log") {
				continue
			}
			if info, err := e.Info(); err == nil && info.ModTime().After(newestTime) {
				newest, newestTime = filepath.Join(dir, e.Name()), info.ModTime()
			}
		}
	}
	if newest == "" {
		return nil, -1
	}
	f, err := os.Open(newest)
	if err != nil {
		return nil, -1
	}
	defer f.Close()
	if st, err := f.Stat(); err == nil && st.Size() > 4<<20 {
		f.Seek(st.Size()-(4<<20), io.SeekStart) // the end of a very long log is what matters
	}
	var lines []string
	sc := bufio.NewScanner(f)
	sc.Buffer(make([]byte, 64<<10), 1<<20)
	for sc.Scan() {
		line := sc.Text()
		i := strings.Index(line, "OutputDebugString: [coop")
		if i < 0 {
			continue
		}
		text := strings.TrimSpace(line[i+len("OutputDebugString: "):])
		if strings.HasPrefix(text, "[coop overlay]") {
			continue // renderer details: noise for players
		}
		text = strings.TrimSpace(strings.TrimPrefix(text, "[coop]"))
		if ts := strings.Fields(line); len(ts) > 0 {
			text = ts[0] + "  " + text // emulator time since the game started
		}
		lines = append(lines, text)
	}
	if len(lines) > max {
		lines = lines[len(lines)-max:]
	}
	return lines, int(time.Since(newestTime).Seconds())
}

// duplicateModules describes modules found in more than one mod folder.
func duplicateModules(owners map[string][]string) string {
	var parts []string
	for _, f := range modFiles {
		if len(owners[f]) > 1 {
			names := append([]string{}, owners[f]...)
			sort.Strings(names)
			parts = append(parts, fmt.Sprintf("%s is in %s", f, strings.Join(names, " and ")))
		}
	}
	return strings.Join(parts, "; ")
}
