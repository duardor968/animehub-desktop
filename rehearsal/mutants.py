"""Each fix taken away on its own: some test has to notice."""
import os, pathlib, subprocess, sys
WIN = os.name == "nt"; B = "out/build/windows-debug" if WIN else "out/build/linux-debug"; TESTS = ["library-turn-test", "update-service-test", "update-manifest-test"]
T, S, U, FU, FL, M = "src/app/library_turn.cpp", "src/core/update/update_service.cpp", "src/updater/main.cpp", f"src/core/platform/file_use_{'win' if WIN else 'linux'}.cpp", f"src/core/platform/file_lock_{'win' if WIN else 'linux'}.cpp", "src/core/update/update_manifest.cpp"
ALL = [  # name, file, before, after, only on Windows
 ("a taken lock is taken all the same", FL, "? Take::Busy : Take::Failed;", "? Take::Taken : Take::Failed;", False),
 ("a lock that fails passes for busy", FL, ": Take::Failed;", ": Take::Busy;", False),
 ("who has the library without listening is not waited for", T, "has_library_ = listens || !holders(Wait::Earlier).isEmpty();", "has_library_ = listens;", False),
 ("after an update the earlier one is not told to quit", T, "const bool leaves = request_.updated || earlier;", "const bool leaves = false;", False),
 ("an earlier one opened meanwhile does not leave without a witness", T, "const bool leaves = request_.updated || earlier;", "const bool leaves = request_.updated;", True),
 ("one that is starting is not waited for", T, "(earlier && UpdateService::isEarlierCopyStarting(request_.installFolder) &&", "(false &&", True),
 ("one with a window and no library is waited for", T, "(earlier && UpdateService::isEarlierCopyStarting(request_.installFolder) &&", "(earlier &&", True),
 ("a running update is not waited for", T, "if (const auto update = UpdateService::runningUpdate(request_.installFolder)) {", "if (const auto update = std::optional<UpdateService::RunningUpdate>()) {", True),
 ("the slow new version is not vouched for", T, "vouched_ = UpdateService::signalHealthy(update->verifyToken) || vouched_;", "vouched_ = false;", True),
 ("the icon stays while the updater goes on", T, "return hasWaited(limits_.updating) ? std::optional(Turn::Elsewhere) : std::nullopt;", "return std::nullopt;", True),
 ("the version before opens after the change", T, "return Turn::Again;", "return std::nullopt;", True),
 ("the new one goes on where the updater went back", T, "if (installed && installed->version != version) {", "if (false) {", True),
 ("a hidden start asks", T, "if (!request_.asks) {\n                    end(Turn::Elsewhere);\n                } else if (!box_) {", "if (!box_) {", False),
 ("the dialog stays with nothing to wait for", T, "box_.reset();\n        }", "}", False),
 ("force ends nobody", T, "platform::endProcess(process);", "(void)process;", False),
 ("cancelling goes on", T, "ask([&] { end(Turn::Elsewhere); });", "ask([] {});", False),
 ("the lock is kept by one that hands over to 0.7.1", T, "lock_.release();\n            return Turn::Elsewhere;", "return Turn::Elsewhere;", False),
 ("what the updater left aside stays", T, "UpdateService::removeEarlierCopy(request_.installFolder);", ";", True),
 ("the 1.0 moved aside that has the lock is told to show", T, "const bool leaves = request_.updated && earlier;" if WIN else "const bool leaves = request_.updated; // the version that started this one", "const bool leaves = false;", False),
 ("the dialog says the same of another account", T, "const bool here = earlier || !holders(Wait::Other).isEmpty();", "const bool here = true;", False),
 ("a plan alone passes for an update", S, "if (!anyProcess(kRunningHelper, here) && !anyProcess(kHelper, here)) {", "if (false) {", True),
 ("an open library is written over", U, "if (!moveFileWithRetry(plan.dbPath, failed_db)) {\n                return;\n            }", "(void)moveFileWithRetry(plan.dbPath, failed_db);", True),
 ("the library is put back though the new version never ran", U, "if (new_version_ran) {", "if (true) {", True),
 ("the notes with marks are not read", M, 'root.value(QStringLiteral("notesMarkdown")).toString();', "QString();", False),
 ("a process of another program is ended", FU, "", "", False),
]
def sh(*a, t=1500): return subprocess.run(a, capture_output=True, text=True, errors="replace", timeout=t)
def build(): r = sh("cmake", "--build", B, "--target", *TESTS, *(["animehub-updater"] if WIN else [])); return r.returncode == 0 or print(r.stdout[-1500:], flush=True)
def test():
    r = sh("ctest", "--test-dir", B, "--timeout", "120", "--output-on-failure", "-R", "^(" + "|".join(TESTS) + ")$"); fails = sorted({l.split("FAIL!  : ")[1].split("(")[0] + "(" + l.split("(", 1)[1].split(")")[0] + ")" for l in r.stdout.splitlines() if "FAIL!  : " in l}); late = [l.strip()[:80] for l in r.stdout.splitlines() if "***Timeout" in l]
    return r.returncode, fails + late
assert build(); print("@@ as it is:", *test(), flush=True); alive = []
for name, file, a, b, win in ALL:
    if not a or (win and not WIN): continue
    p = pathlib.Path(file); text = p.read_text(encoding="utf-8")
    if text.count(a) < 1: print("@@ ??", name, "not found", flush=True); alive.append(name); continue
    p.write_text(text.replace(a, b, -1 if file == FL else 1), encoding="utf-8", newline="\n")
    if not build(): print("@@ does not build:", name, flush=True)
    else:
        code, fails = test(); print("@@ " + ("caught" if code else "ALIVE "), name, fails, flush=True)
        if not code: alive.append(name)
    p.write_text(text, encoding="utf-8", newline="\n")
print("@@ alive:", alive)
