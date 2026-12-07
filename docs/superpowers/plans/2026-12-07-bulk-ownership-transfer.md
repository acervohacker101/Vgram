# Bulk Ownership Transfer / Clone-to-Account Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Let the active Vgram account transfer ownership of (or clone and then transfer) 1..N selected groups/channels to another account logged in the same Vgram, with a resumable job and a progress window.

**Architecture:** Reuse the existing clone pipeline (`AyuBulkForward::DuplicateGroupImpl`, exposed as `CloneGroupCore`) to make the copy inside the current account; then a new `VgramTransfer` module makes the target account join (invite link imported by the target's own `Main::Session`) and runs `messages.editChatCreator` with an SRP check computed from the 2FA password kept only in memory. A `BulkJob` drives items sequentially on a `crl::async` thread and persists JSON after every status change.

**Tech Stack:** C++20, Qt 5.15 widgets (progress window, same style as `CloneProgressWindow`), tdesktop MTProto (`session->api().request(...)`), `TimedCountDownLatch` for sync-over-async, `Core::ComputeCloudPasswordCheck` for SRP, QJson for persistence.

## Global Constraints

- All MTP requests run on the main thread via `crl::on_main`; the worker thread waits on `TimedCountDownLatch` (pattern in `ayu/features/members/member_tools.cpp`, function `AddSingleMember`).
- Never write the 2FA password to disk or log. Clear it (`password.fill(QChar(0)); password.clear()`) when the job ends.
- Original account stays admin after transfer (no leave).
- Basic groups (`ChatData`) are not migrated automatically: a transfer failure on them is reported as "Basic group: convert to supergroup first."
- UI strings in English, like the existing Vgram menu items.
- Build: `"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe" --build D:\TBuild\tdesktop\out --config Debug --target Telegram -- -m -v:m`. There is no unit-test framework for these features; each task ends with a compile and the manual checks listed.
- New files go in `Telegram/SourceFiles/ayu/features/transfer/` and are listed in `Telegram/CMakeLists.txt` inside `ayugram_files`, right after the `ayu/features/sync/sync_hooks.h` line.
- Job file location: `QStandardPaths::AppDataLocation + "/vgram_bulk_job_<ownerUserId>.json"` (same place the VPS feature keeps `vgram_vps.json`; the spec said tdata, this is the established Vgram convention and works with `-workdir` profiles because the file name carries the user id).

---

### Task 1: Expose the clone core from bulk_forward

**Files:**
- Modify: `Telegram/SourceFiles/ayu/features/forward/bulk_forward.h`
- Modify: `Telegram/SourceFiles/ayu/features/forward/bulk_forward.cpp`

**Interfaces produced (namespace `AyuBulkForward`, header):**
- `struct TopicInfo`, `struct DuplicateState`: moved verbatim from the .cpp (today at lines 122-191).
- `void WaitWhilePaused(std::atomic<bool> &paused, std::atomic<bool> &stopRequested);`
- `void EnumerateGroupContents(not_null<Main::Session*>, not_null<PeerData*> source, std::shared_ptr<DuplicateState>);` blocking.
- `PeerData *CloneGroupCore(not_null<Main::Session*>, not_null<PeerData*> source, std::shared_ptr<DuplicateState>, Data::ForwardOptions);` blocking, returns the copy or `nullptr`, no UI.
- `QString BuildProgressText(const std::shared_ptr<DuplicateState>&);`

- [ ] **Step 1:** Cut `struct TopicInfo` and `struct DuplicateState` from the anonymous namespace in the .cpp and paste them into the header inside `namespace AyuBulkForward`, before the function declarations. Header gains `#include <atomic>`, `#include <mutex>`, `#include "base/flat_set.h"`, `#include "ayu/features/forward/copy_forward.h"`.
- [ ] **Step 2:** Declare the four functions above in the header.
- [ ] **Step 3:** In the .cpp, move `WaitWhilePaused`, `EnumerateGroupContents` and `BuildProgressText` out of the anonymous namespace (close it before them with `} // namespace`, reopen `namespace {` after). Create `CloneGroupCore` from the body of `DuplicateGroupImpl`: everything from `CloneLogOpen()` to `state->running = false;`, taking `session` instead of `controller`; on `!newPeer` keep the log/phase/running lines, drop the toast, `return nullptr;`; at the end `return newPeer;`. `DuplicateGroupImpl` becomes a wrapper:

```cpp
void DuplicateGroupImpl(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> sourcePeer,
		std::shared_ptr<DuplicateState> state,
		Data::ForwardOptions options) {
	const auto newPeer = CloneGroupCore(
		&controller->session(), sourcePeer, state, options);
	crl::on_main([=] {
		if (!newPeer) {
			controller->showToast(u"Failed to create group."_q);
			return;
		}
		const auto sent = state->sentMessages.load();
		const auto skipped = state->skippedMessages.load();
		if (state->stopRequested) {
			controller->showToast(
				u"Cloning cancelled. %1 messages forwarded."_q.arg(sent));
		} else {
			auto msg = u"Group duplicated! %1 messages forwarded."_q.arg(sent);
			if (skipped > 0) {
				msg += u" (%1 skipped)"_q.arg(skipped);
			}
			controller->showToast(msg);
		}
		controller->showPeerHistory(
			newPeer, Window::SectionShow::Way::Forward);
	});
}
```

- [ ] **Step 4:** Build. Expected: links.
- [ ] **Step 5:** Manual: "Duplicate group/channel..." on a small group still works (toast + opens the copy).
- [ ] **Step 6:** Commit `refactor(bulk_forward): expose CloneGroupCore and DuplicateState for reuse`.

---

### Task 2: ownership_transfer: cross-account join, SRP transfer, preflight

**Files:**
- Create: `Telegram/SourceFiles/ayu/features/transfer/ownership_transfer.h`
- Create: `Telegram/SourceFiles/ayu/features/transfer/ownership_transfer.cpp`
- Modify: `Telegram/CMakeLists.txt`

**Interfaces produced (namespace `VgramTransfer`):**

```cpp
struct StepResult {
	bool ok = false;
	QString error;            // MTP error type, or local human text.
	int floodWaitSeconds = 0; // >0 when the server asked to wait.
};
[[nodiscard]] bool IsJobFatalError(const QString &type);
[[nodiscard]] QString DescribeTransferError(const QString &type);
[[nodiscard]] std::vector<not_null<Main::Session*>> OtherSessions(
	not_null<Main::Session*> current);
// All blocking; worker thread only.
[[nodiscard]] StepResult PreflightSync(
	not_null<Main::Session*> owner, not_null<PeerData*> ownedPeer);
[[nodiscard]] StepResult EnsureTargetIsMemberSync(
	not_null<Main::Session*> owner, not_null<PeerData*> peer,
	not_null<Main::Session*> target);
[[nodiscard]] StepResult TransferOwnershipSync(
	not_null<Main::Session*> owner, not_null<PeerData*> peer,
	not_null<Main::Session*> target, const QString &password);
void CopyPhotoAndRightsSync(
	not_null<Main::Session*> owner, not_null<PeerData*> source,
	not_null<PeerData*> copy, Fn<void(const QString&)> log);
```

- [ ] **Step 1: Helpers** (anonymous namespace): `kLatchTimeout = std::chrono::minutes(5)`; `ParseFloodWait(type)` (same parsing as `member_tools.cpp`: `FLOOD_WAIT_` / `FLOOD_PREMIUM_WAIT_`, number after the last `_`, default 60); `FromError(const MTP::Error&) -> StepResult` (error = type, floodWaitSeconds parsed); `InviteHashFromLink(link)` (text after the last `+`, else after the last `/`).

- [ ] **Step 2: `OtherSessions`** iterates `Core::App().domain().accounts()` (`AccountWithIndex {index, account}`), collects `account->maybeSession()` when non-null and `!= current`.

- [ ] **Step 3: `IsJobFatalError`** is true for `PASSWORD_HASH_INVALID`, `PASSWORD_MISSING`, prefixes `PASSWORD_TOO_FRESH_`, `SESSION_TOO_FRESH_`, `AUTH_KEY_`, and `SESSION_REVOKED`. **`DescribeTransferError`** maps: `PASSWORD_HASH_INVALID` "Wrong 2FA password."; `PASSWORD_MISSING` "This account has no 2FA password."; `*_TOO_FRESH_N` "2FA password was changed recently. Wait %1 h." / "This session is too new. Wait %1 h." with hours = ceil(N/3600); `CHANNELS_ADMIN_PUBLIC_TOO_MUCH` "Target owns too many public channels."; `CHANNELS_ADMIN_LOCATED_TOO_MUCH` "Target owns too many location-based groups."; `ADMINS_TOO_MUCH` "Too many admins in this chat."; `CHANNELS_TOO_MUCH` "Target is already in too many groups/channels."; `CHAT_CREATOR_REQUIRED` "Only the creator can transfer this chat."; `PARTICIPANT_MISSING` "Target is not a member of this chat."; `USER_PRIVACY_RESTRICTED` "Target privacy settings block this."; `CHAT_ID_INVALID`/`PEER_ID_INVALID` "Basic group: convert to supergroup first."; otherwise the type itself.

- [ ] **Step 4: `PreflightSync`** mirrors `ChannelOwnershipTransfer::start` (`boxes/peers/channel_ownership_transfer.cpp`): send `MTPmessages_EditChatCreator(ownedPeer->input(), MTP_inputUserEmpty(), MTP_inputCheckPasswordEmpty())`; on `.fail` set `result = FromError(error); result.ok = !IsJobFatalError(result.error)` (any non-fatal error means "ready"); on `.done` set ok. Latch-wait 5 min.

- [ ] **Step 5: `EnsureTargetIsMemberSync`:**
  (a) On main: `target->data().peerLoaded(peer->id)`; if found and `amIn()` (channel or chat), skip to (d).
  (b) Owner: `MTPmessages_ExportChatInvite(MTP_flags(0), peer->input(), MTPint(), MTPint(), MTPstring(), MTPStarsSubscriptionPricing())`; match `MTPDchatInviteExported` → `qs(data.vlink())`. Fail → return `FromError`.
  (c) Target: `MTPmessages_ImportChatInvite(MTP_string(hash))`; `.done`: match `chatInviteJoinResultUpdates` → `target->api().applyUpdates(data.vupdates())`; `chatInviteJoinResultRequested` → `requestSent = true`. `.fail`: `USER_ALREADY_PARTICIPANT` ok; `INVITE_REQUEST_SENT` ok + requestSent; else return error. If `requestSent`: sleep 2 s, owner sends `MTPmessages_HideChatJoinRequest(MTP_flags(Flag::f_approved), peer->input(), owner->data().user(target->userId())->inputUser())`, applyUpdates; fail → return error.
  (d) Up to 2 attempts, 2 s apart: owner loads participants so the target user gets an access hash: channel → `MTPchannels_GetParticipants(inputChannel, MTP_channelParticipantsRecent(), MTP_int(0), MTP_int(200), MTP_long(0))`, on done `owner->data().processUsers(data.vusers())`; chat → `MTPmessages_GetFullChat(chat->inputChat())`, `processUsers(result.data().vusers())`. Then `loaded = !owner->data().user(target->userId())->isInaccessible()`. Return ok when loaded, else `{false, "Target user not loaded in this account."}`.

- [ ] **Step 6: `TransferOwnershipSync`** (fresh SRP every call because `srp_id` is single use):

```cpp
owner->api().request(MTPaccount_GetPassword()).done([=](const MTPaccount_Password &pwd) {
	const auto request = Core::ParseCloudPasswordCheckRequest(pwd.data());
	if (!request) { result->error = u"PASSWORD_MISSING"_q; latch->countDown(); return; }
	const auto utf8 = password.toUtf8();
	const auto hash = Core::ComputeCloudPasswordHash(request.algo, bytes::make_span(utf8));
	const auto check = Core::ComputeCloudPasswordCheck(request, hash);
	if (!check) { result->error = u"PASSWORD_HASH_INVALID"_q; latch->countDown(); return; }
	const auto user = owner->data().user(target->userId());
	owner->api().request(MTPmessages_EditChatCreator(
		peer->input(), user->inputUser(), check.result
	)).done([=](const MTPUpdates &updates) {
		owner->api().applyUpdates(updates); result->ok = true; latch->countDown();
	}).fail([=](const MTP::Error &error) {
		*result = FromError(error); latch->countDown();
	}).send();
}).fail([=](const MTP::Error &error) { *result = FromError(error); latch->countDown(); }).send();
```
Capture `targetUserId = target->userId()` before `crl::on_main` (don't touch `target` on the worker thread).

- [ ] **Step 7: `CopyPhotoAndRightsSync`:** (1) if source is a group (ChatData, or megagroup) and copy is a channel: `MTPmessages_EditChatDefaultBannedRights(copy->input(), RestrictionsToMTP({ rights, 0 }))` with `rights = srcChat ? srcChat->defaultRestrictions() : srcChannel->defaultRestrictions()`; log failures, continue. (2) Photo: on main, `photoId = source->userpicPhotoId()`; if `!photoId || photoId == PeerData::kUnknownPhotoId` skip; `photo = owner->data().photo(photoId)`, `media = photo->createMediaView()`, `origin = Data::FileOrigin(Data::FileOriginPeerPhoto(source->id))`; if `media->image(Data::PhotoSize::Large)` is null call `media->wanted(Large, origin)` and subscribe `owner->downloaderTaskFinished()` in an `rpl::lifetime` held in a `shared_ptr`, counting the latch down once the image appears; worker waits 2 min; then `image = img->original()`. (3) Upload on main: `owner->api().peerPhoto().upload(copy, Api::PeerPhoto::UserPhoto{ .image = image }, [=]{ latch->countDown(); })`; wait 2 min. Destroy the lifetime on the main thread (`crl::on_main([lifetime]{})`).

- [ ] **Step 8:** Includes for the .cpp: `apiwrap.h`, `api/api_peer_photo.h`, `ayu/utils/telegram_helpers.h`, `core/application.h`, `core/core_cloud_password.h`, `data/data_channel.h`, `data/data_chat.h`, `data/data_chat_participant_status.h`, `data/data_file_origin.h`, `data/data_photo.h`, `data/data_photo_media.h`, `data/data_session.h`, `data/data_user.h`, `main/main_account.h`, `main/main_domain.h`, `main/main_session.h`, `ui/image/image.h`, `<thread>`.
- [ ] **Step 9:** CMake: add both files. Build. Expected: compiles (no callers yet).
- [ ] **Step 10:** Commit `feat(transfer): cross-account join, SRP ownership transfer and preflight helpers`.

---

### Task 3: bulk_transfer_job: model, pipeline loop, persistence

**Files:**
- Create: `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_job.h`
- Create: `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_job.cpp`
- Modify: `Telegram/CMakeLists.txt`

**Interfaces produced (namespace `VgramTransfer`):**

```cpp
enum class JobMode { Transfer, CloneAndTransfer };
enum class ItemStatus { Pending, Cloning, CopyCreated, Joining, Transferring, Done, Skipped, Failed };
struct JobItem {
	PeerId peerId; QString title; ItemStatus status = ItemStatus::Pending;
	PeerId copyPeerId = 0; QString error; int64 updatedAt = 0;
};
struct BulkJob {
	int version = 1; JobMode mode = JobMode::Transfer;
	UserId ownerUserId; UserId targetUserId;
	bool hideSender = false; QString translateTo; int64 createdAt = 0;
	std::vector<JobItem> items;
	// runtime only
	QString password;
	std::atomic<bool> stopRequested = false, paused = false, running = false, fatal = false;
	std::atomic<int> currentIndex = -1;
	QString fatalError; QString currentStep;                 // guarded by mutex
	std::shared_ptr<AyuBulkForward::DuplicateState> currentClone; // guarded by mutex
	mutable std::mutex mutex;
	[[nodiscard]] int doneCount() const; [[nodiscard]] int resolvedCount() const;
	[[nodiscard]] bool finished() const; // all resolved, or fatal
};
[[nodiscard]] QString JobFilePath(UserId ownerUserId);
void SaveJob(const BulkJob &job);
[[nodiscard]] std::shared_ptr<BulkJob> LoadJob(UserId ownerUserId);
void DeleteJob(UserId ownerUserId);
void RunJob(std::shared_ptr<BulkJob> job, not_null<Main::Session*> owner,
	Fn<void()> onChanged, Fn<void()> onFinished); // callbacks on main thread
[[nodiscard]] QString StatusText(ItemStatus status);
```

- [ ] **Step 1:** Header as above (includes `ayu/features/forward/bulk_forward.h`, `<atomic>`, `<mutex>`, `<vector>`).
- [ ] **Step 2: Persistence.** JSON keys: `version, mode ("transfer"|"clone"), ownerUserId, targetUserId, hideSender, translateTo, createdAt, items[]` with `peerId` (string of `.value`), `title`, `status` (int), `copyPeerId` (string), `error`, `updatedAt`. Write to `path + ".tmp"` then replace. Lock `mutex` while reading fields. `LoadJob` returns `nullptr` unless `version == 1` and items non-empty.
- [ ] **Step 3: Logger.** Copy the `CloneLog*` trio from `bulk_forward.cpp` as `JobLogOpen/JobLog/JobLogClose` writing `Desktop/vgram_bulk_transfer.log`.
- [ ] **Step 4: Helpers.** `SetStatus(job, index, status, error, onChanged)`: under lock update item + `updatedAt`, then `SaveJob`, `JobLog`, `crl::on_main(onChanged)`. `SetStep(job, text)`: under lock set `currentStep`. `WithRetry(job, Fn<StepResult()>)`: up to 3 attempts; before each, return `{false,"Stopped."}` if `stopRequested`, else `WaitWhilePaused(job->paused, job->stopRequested)`; return on ok or fatal; on `floodWaitSeconds > 0` set step "Waiting N s (FLOOD_WAIT)..." and sleep N*1.1 s, else sleep 3 s.
- [ ] **Step 5: `RunJob`** on `crl::async`:
  1. Resolve `target` from `OtherSessions(owner)` by `userId() == job->targetUserId`; if none, finish with fatal "Target account is not logged in."
  2. Preflight once, on the first item whose peer is loaded and `amCreator()`; fatal → finish with `DescribeTransferError`.
  3. For each item not Done/Skipped/Failed: set `currentIndex`; `source = owner->data().peerLoaded(peerId)` (Failed "Chat not found in this account." if null).
     - Clone mode: if status is CopyCreated/Joining/Transferring, `peerToTransfer = peerLoaded(copyPeerId)` (Failed "Copy not found; cannot resume." if null). Otherwise (Pending or Cloning: log "previous partial copy left in account"), set Cloning, create `DuplicateState` with `translateLang = translateTo`, publish it as `currentClone`, `EnumerateGroupContents`, then start a bridge `std::thread` that every 300 ms copies `job->stopRequested`/`job->paused` into the state until the clone ends; `state->running = true`; `copy = CloneGroupCore(owner, source, state, hideSender ? NoSenderNames : PreserveInfo)`; `state->running = false`; join the bridge; clear `currentClone`. Null copy → Failed "Clone failed." (unless stopped). Record `copyPeerId` under lock, set CopyCreated, run `CopyPhotoAndRightsSync` (log callback = JobLog), `peerToTransfer = copy`.
     - Set Joining; `WithRetry(EnsureTargetIsMemberSync(owner, peerToTransfer, target))`; fatal → finish; non-fatal → Failed "Join failed: <describe>", continue.
     - Set Transferring; copy password under lock; `WithRetry(TransferOwnershipSync(...))`; wipe the local copy; fatal → set item Failed ("Copy created, transfer failed: X" in clone mode, "Transfer failed: X" otherwise) and finish(X); non-fatal → Failed X, continue; ok → Done; sleep 2 s.
  4. `finish(fatalText)`: under lock set `fatal/fatalError`, wipe `password`, clear `currentClone`; `running = false`; if `finished()` and no fatal → `DeleteJob`; close log; `crl::on_main(onChanged; onFinished)`.
- [ ] **Step 6:** `StatusText`: Pending "Pending", Cloning "Cloning...", CopyCreated "Copy created", Joining "Inviting target...", Transferring "Transferring...", Done "Done", Skipped "Skipped", Failed "Failed".
- [ ] **Step 7:** CMake, build. Commit `feat(transfer): resumable bulk job with clone, join and transfer pipeline`.

---

### Task 4: bulk_transfer_ui: selection box, progress window, resume offer

**Files:**
- Create: `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_ui.h`
- Create: `Telegram/SourceFiles/ayu/features/transfer/bulk_transfer_ui.cpp`
- Modify: `Telegram/CMakeLists.txt`

**Interfaces produced (namespace `VgramTransfer`):**
```cpp
void ShowBulkTransferBox(not_null<Window::SessionController*> controller,
	PeerData *preselected, JobMode mode);
void MaybeOfferResume(not_null<Window::SessionController*> controller);
[[nodiscard]] bool HasOtherAccounts(not_null<Main::Session*> session);
```

- [ ] **Step 1:** `HasOtherAccounts` = `!OtherSessions(session).empty()`.
- [ ] **Step 2: Selection box** (`Ui::GenericBox`, title "Transfer / clone to account"), top to bottom:
  1. Target account: `Ui::RadiobuttonGroup` (value = index into `OtherSessions`), one `Ui::Radiobutton` per session: `"%1 (+%2)"` with `session->user()->name()` and `phone()`; default 0.
  2. Mode: `Ui::RadiobuttonGroup` 0 "Transfer ownership" / 1 "Clone and transfer copy"; initial from `mode`.
  3. Clone options in a `Ui::SlideWrap<Ui::VerticalLayout>` visible only for mode 1: `Ui::Checkbox` "Hide sender name"; `Ui::Checkbox` "Translate content" + language button exactly as in `ShowDuplicateGroupBox` (`AyuCopy::LastLanguageCode`, `AyuCopy::ShowLanguageBox`, `Settings::AddButtonWithLabel`).
  4. Search `Ui::InputField` (`st::defaultInputField`, placeholder "Search chats").
  5. Row with two `Ui::RoundButton` (`st::defaultActiveButton`) "Select all" / "Clear" and a `Ui::FlatLabel` "N selected".
  6. Chat list: `Ui::VerticalLayout` with one `Ui::Checkbox` per row. Rows built once from `session->data().enumerateGroups` (skip `!amIn()`) and `enumerateBroadcasts` (skip `!amIn()`), each `{ peer, creator = amCreator(), check }`, sorted by lower-case name. Label `"%1  ·  %2"` with kind "channel"/"forum"/"group" and `" · N members"` when `membersCount() > 0`. `preselected` starts checked. `refreshList()`: `check->setVisible(matchesSearch && (mode == 1 || row.creator))`, update counter; call on search change, mode change, Select all (visible only) / Clear.
  7. `Ui::PasswordInput` (`st::defaultInputField`, placeholder "2FA password of this account").
  8. Buttons "Start" / "Cancel".
  Start: validations with toasts "Select at least one chat.", "Enter the 2FA password.", "No other account is logged in."; build `BulkJob` (mode, ownerUserId, targetUserId, hideSender, translateTo if checked, createdAt, items from checked visible rows), `job->password = password->getLastText()`, `SaveJob`, `closeBox`, `StartJobWithWindow`.
- [ ] **Step 3: `BulkTransferWindow`** (`QWidget`, `Qt::Window | WindowMinimizeButtonHint | WindowCloseButtonHint`, width 560, min height 420, dark stylesheet copied from `CloneProgressWindow`): `QLabel _header` ("Transfer to <name>" / "Clone and transfer to <name>"), `QProgressBar _items` (0..N, format "%v/%m chats"), `QLabel _current` (title + `currentStep` + `BuildProgressText(currentClone)` when non-null), `QListWidget _list` (row per item "<title> — <StatusText> <error>", colors Done `#4CAF50`, Failed `#F44336`, in progress `#64b4ff`), buttons Pause/Continue (`job->paused`), Stop (`job->stopRequested`), Close (enabled when `!running`). `QTimer` 400 ms → `refresh()`. When `!running`: header suffix " — finished" / " — stopped" / " — ERROR: <fatalError>", Pause hidden, Stop becomes Close. `closeEvent`: if running set `stopRequested`; `deleteLater()`.
- [ ] **Step 4: `StartJobWithWindow(controller, job)`** (file-local): create the window (`QPointer`), show/raise, `RunJob(job, session, [win]{ if (win) win->refresh(); }, [=]{ toast "Bulk job finished: %1 done, %2 failed." or the fatal error })`.
- [ ] **Step 5: `MaybeOfferResume`:** `LoadJob(session->userId())`; if null return; `Ui::MakeConfirmBox` text "A bulk transfer job with %1 pending chats was interrupted. Resume it?", confirm "Resume" → `AskPasswordAndRun` (small `GenericBox` with `Ui::PasswordInput` + "Continue"; checks target still in `OtherSessions`, else toast "Target account is not logged in."; sets `job->password`; `StartJobWithWindow`), cancel "Discard" → `DeleteJob`.
- [ ] **Step 6:** CMake, build. Commit `feat(transfer): bulk selection box, progress window and resume prompt`.

---

### Task 5: Hooks: context menu, Preferences > Other, resume on startup

**Files:**
- Modify: `Telegram/SourceFiles/ayu/ui/context_menu/context_menu.h` and `.cpp` (after `AddVerifySyncAction`)
- Modify: `Telegram/SourceFiles/window/window_peer_menu.cpp` (`fillContextMenuActions`, `fillHistoryActions`)
- Modify: `Telegram/SourceFiles/ayu/ui/settings/settings_other.cpp` (after `ayu/importBackup`)
- Modify: `Telegram/SourceFiles/window/window_session_controller.cpp` (end of constructor)
- Modify: `DEVELOPMENT_STATUS.md`

- [ ] **Step 1:** `AyuUi::AddTransferOwnershipAction(PeerData*, not_null<SessionController*>, const PeerMenuCallback&)`: requires `amCreator()` (channel or chat) and `HasOtherAccounts`; label "Transfer ownership to account...", icon `&st::menuIconInvite`, opens `ShowBulkTransferBox(controller, peer, JobMode::Transfer)`. `AddCloneToAccountAction`: requires `amIn()` and `HasOtherAccounts`; label "Clone to account...", icon `&st::menuIconCopy`, `JobMode::CloneAndTransfer`.
- [ ] **Step 2:** `window_peer_menu.cpp`: after each `AyuUi::AddVerifySyncAction(_peer, _controller, _addAction);` (two places) add the two new calls.
- [ ] **Step 3:** `settings_other.cpp`: button `{ .id = "ayu/bulkTransfer", .title = "Transfer / clone groups in bulk...", .icon = { &st::menuIconInvite }, .onClick = ShowBulkTransferBox(controller, nullptr, JobMode::Transfer) }`.
- [ ] **Step 4:** `SessionController` constructor end: `base::call_delayed(5000, this, [=] { VgramTransfer::MaybeOfferResume(this); });` (include `base/call_delayed.h`).
- [ ] **Step 5:** Build.
- [ ] **Step 6: Manual tests** (profile copy in `D:\TBuild\vgram-729-test`, two accounts logged in):
  1. Owned supergroup → "Transfer ownership to account..." → only owned chats listed, the clicked one checked; Start → Joining, Transferring, Done; target is owner, original still admin.
  2. Wrong password → item "Transfer failed: Wrong 2FA password.", header ERROR, nothing else touched.
  3. "Clone to account..." on a small forum → "<name> (copy)" with photo, topics, messages, owned by target.
  4. Preferences > Other → 3 chats → 3 Done.
  5. Close Vgram after the first Done of a 3-chat job → reopen → Resume → password → continues at item 2.
  6. Single account logged in → menu items absent; Preferences button opens the box; Start toasts "No other account is logged in."
- [ ] **Step 7:** Commit `feat: transfer ownership / clone to another logged-in account, in bulk`.
- [ ] **Step 8:** `DEVELOPMENT_STATUS.md`: new section "Transferência de propriedade e clonagem para outra conta" (files, flow, limits: 2FA required, FLOOD_WAIT, basic groups not migrated, job file location). Commit `docs: bulk ownership transfer feature`.
