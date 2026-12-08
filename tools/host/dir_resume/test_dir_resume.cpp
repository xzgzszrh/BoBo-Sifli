// SF-USERFIX host test (U18): the SiFli directory File's position()/seekSet() (hal/sifli/storage_backend.cpp: entries
// read since open/rewind; seek = rewinddir + reread) against the way BoBo阅读's library walk uses them
// (src/reading/library/LibraryBuilder.cpp walk(): position() -> close -> walk the subfolder -> reopen -> seekSet()).
// The same logic on POSIX opendir/readdir (RT-Thread DFS readdir has the same contract), on a synthetic tree: every
// file must be visited exactly once, also with subfolders first, last, nested, empty, and many siblings.
//   wsl -d Ubuntu -- sh tools/host/dir_resume/run.sh
#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>

namespace {
struct DirFile {  // the directory half of hal/sifli/storage_backend.cpp File
  DIR* dir = nullptr;
  uint32_t dirIndex = 0;
  std::string path;
  bool open(const std::string& p) {
    path = p;
    dir = opendir(p.c_str());
    dirIndex = 0;
    return dir != nullptr;
  }
  void close() {
    if (dir) closedir(dir);
    dir = nullptr;
  }
  size_t position() const { return dirIndex; }
  bool seekSet(size_t pos) {
    rewinddir(dir);
    dirIndex = 0;
    while (dirIndex < pos) {
      if (!readdir(dir)) return false;
      ++dirIndex;
    }
    return true;
  }
  // openNextFile(): skips "." and "..", counts every readdir
  bool next(std::string& name, bool& isDir) {
    struct dirent* e;
    do {
      e = readdir(dir);
      if (e) ++dirIndex;
    } while (e && (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")));
    if (!e) return false;
    name = e->d_name;
    struct stat st;
    isDir = stat((path + "/" + name).c_str(), &st) == 0 && S_ISDIR(st.st_mode);
    return true;
  }
};

std::map<std::string, int> g_seen;
int g_fail = 0;

// LibraryBuilder walk()'s directory handling, verbatim in structure.
void walk(const std::string& path) {
  DirFile dir;
  if (!dir.open(path)) return;
  std::string name;
  bool isDir;
  while (dir.next(name, isDir)) {
    const std::string child = path + "/" + name;
    if (isDir) {
      const size_t resume = dir.position();
      dir.close();
      walk(child);
      if (!dir.open(path) || !dir.seekSet(resume)) {
        printf("FAIL cannot resume %s at %zu\n", path.c_str(), resume);
        ++g_fail;
        return;
      }
      continue;
    }
    ++g_seen[child];
  }
  dir.close();
}

void mk(const std::string& p) { mkdir(p.c_str(), 0755); }
void touch(const std::string& p) {
  FILE* f = fopen(p.c_str(), "w");
  if (f) fclose(f);
}
}  // namespace

int main() {
  char tmpl[] = "/tmp/bobo-dir-resume-XXXXXX";
  const std::string root = mkdtemp(tmpl);
  int expected = 0;
  auto file = [&](const std::string& p) { touch(root + p); ++expected; };
  // the user's card shape: a subfolder first (/metalio/e-ink), books, nested folders, an empty folder, many siblings
  mk(root + "/metalio"); mk(root + "/metalio/e-ink"); file("/metalio/e-ink/Read_Before_Upload.txt");
  mk(root + "/Books"); file("/Books/a.epub"); file("/Books/b.epub");
  mk(root + "/Books/series"); file("/Books/series/c.epub"); mk(root + "/Books/series/deep"); file("/Books/series/deep/d.epub");
  file("/Books/e.epub");
  mk(root + "/empty");
  for (int i = 0; i < 40; ++i) {
    file("/f" + std::to_string(i) + ".epub");
    if (i % 7 == 0) { mk(root + "/d" + std::to_string(i)); file("/d" + std::to_string(i) + "/x.epub"); }
  }
  walk(root);
  int visited = 0;
  for (const auto& kv : g_seen) {
    visited += kv.second;
    if (kv.second != 1) { printf("FAIL %s visited %d times\n", kv.first.c_str(), kv.second); ++g_fail; }
  }
  if (static_cast<int>(g_seen.size()) != expected) { printf("FAIL %zu distinct files, expected %d\n", g_seen.size(), expected); ++g_fail; }
  printf("%s: %d files expected, %zu distinct, %d visits, %d failure(s)\n", g_fail ? "FAILED" : "ALL PASS", expected,
         g_seen.size(), visited, g_fail);
  std::string cmd = "rm -rf '" + root + "'";
  if (system(cmd.c_str())) {}
  return g_fail ? 1 : 0;
}
