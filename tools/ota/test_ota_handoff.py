#!/usr/bin/env python3
"""Source-level regression checks for the OTA confirm -> progress handoff.

The dialog/progress overlays depend on LVGL, FreeRTOS and the display
adapter, so they cannot run on the host. These checks pin the ordering
invariants that keep the underlying page from being painted between the
confirm dialog and the progress screen, plus the failure-path releases.
They do not replace on-device verification.

Run from the repository root:
    python3 tools/ota/test_ota_handoff.py [repo_root]
"""

import pathlib
import sys

ROOT = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else pathlib.Path(__file__).resolve().parents[2]

failures = []


def check(ok, what):
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures.append(what)


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8")


def segment(text, start, end):
    i = text.find(start)
    if i < 0:
        return ""
    j = text.find(end, i + len(start)) if end else len(text)
    return text[i:] if j < 0 else text[i:j]


confirm = read("main/ui/apps/update/ota_confirm_dialog.cc")
progress = read("main/ui/apps/update/ota_upgrade_screen.cc")
firmware = read("main/sysmgmt/update/firmware_update.cc")
about = read("main/ui/apps/settings/settings_about_tab.cc")

# Choosing Upgrade keeps the backdrop and locks the modal; other choices tear down.
finish = segment(confirm, "void FinishChoice", "static void OnMaskClicked")
upgrade_branch = segment(finish, "Choice::Upgrade", "} else {")
check("BeginHandoffUi()" in upgrade_branch, "FinishChoice Upgrade enters handoff")
check("TeardownUi()" not in upgrade_branch, "FinishChoice Upgrade does not tear down backdrop")
check("s_handoff.load" in finish, "FinishChoice is guarded against repeat choices during handoff")
check("TeardownUi()" in segment(finish, "} else {", "auto cb"), "non-upgrade choices still tear down")

handoff = segment(confirm, "static void BeginHandoffUi", "void FinishChoice")
check("UiModalPolicy::Locked" in handoff, "handoff modal is Locked (Back/Home cannot cancel)")
check("LangString_UPGRADING" in handoff, "handoff shows upgrading text")

complete = segment(confirm, "void OtaConfirmDialog::CompleteHandoff", "bool OtaConfirmDialog::IsActive")
check("s_handoff.exchange(false" in complete and "TeardownUi()" in complete,
      "CompleteHandoff removes backdrop only when handoff was pending")

# Progress overlay completes the handoff in its build callback; Dismiss
# releases any retained backdrop on failure paths.
build = segment(progress, "static void BuildUi", "static bool LvAsyncCallLocked")
check(0 <= build.find("s_ui_alive.store(true") < build.find("OtaConfirmDialog::CompleteHandoff()"),
      "progress BuildUi completes handoff after overlay is alive")
dismiss = segment(progress, "void OtaUpgradeScreen::Dismiss", "bool OtaUpgradeScreen::IsActive")
check(0 <= dismiss.find("OtaConfirmDialog::Dismiss()") < dismiss.find("return;"),
      "progress Dismiss releases retained confirm backdrop")

# Both execution paths show progress before the potentially slow prepare step,
# and a prepare failure dismisses with a failure alert.
for name, start, end in [
    ("TrySdCard", "bool FirmwareUpdate::TrySdCard", "bool FirmwareUpdate::UpgradeFromUrl"),
    ("UpgradeFromUrl", "bool FirmwareUpdate::UpgradeFromUrl", "void FirmwareUpdate::PrepareBoot"),
]:
    body = segment(firmware, start, end)
    check(0 <= body.find("OtaUpgradeScreen::Show") < body.find("PrepareExecution()"),
          f"{name} shows progress before PrepareExecution")
    prepare_fail = segment(body, "if (!PrepareExecution())", "UiShowSystemAlert(LangString_OTA_UPGRADE")
    check("OtaUpgradeScreen::Dismiss()" in prepare_fail and "LangString_UPGRADE_FAILED" in prepare_fail,
          f"{name} prepare failure dismisses progress and alerts")

# Boot check: upgrade not accepted releases the handoff on both sub-paths.
check_version = segment(firmware, "bool FirmwareUpdate::CheckVersion", "void FirmwareUpdate::FinishUpgrade")
check(check_version.count("OtaConfirmDialog::Dismiss()") >= 2,
      "CheckVersion releases handoff when upgrade is not accepted or busy")

# About page: stale generation, dead tab and rejected request all release.
callback = segment(about, "OtaConfirmDialog::Mode::About", "s_about_prompt = shown;")
check(callback.count("OtaConfirmDialog::Dismiss()") >= 3,
      "About callback releases handoff on stale gen / dead tab / rejected request")

# Push auto-upgrade timeout enters handoff instead of dismissing first.
blocking = segment(confirm, "OtaConfirmDialog::ShowBlocking", "bool OtaConfirmDialog::ShowAsync")
timeout = segment(blocking, "xSemaphoreTake", "return s_sync.choice;")
check("BeginHandoffUi()" in timeout, "auto-upgrade timeout enters handoff without dismissing backdrop")
check("s_handoff.load" in timeout and "s_sync.choice" in timeout,
      "timeout resolution respects an already-decided choice")

print(f"\n{len(failures)} failure(s)")
sys.exit(1 if failures else 0)
