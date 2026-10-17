// This is the source code of AyuGram for Desktop.
//
// We do not and cannot prevent the use of our code,
// but be respectful and credit the original author.
//
// Copyright @Radolyn, 2026
#pragma once

#include "ayu/features/vps/vps_client.h"

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Settings::Builder {
class SectionBuilder;
} // namespace Settings::Builder

namespace Settings::AyuBuilder {
class AyuSectionBuilder;
} // namespace Settings::AyuBuilder

namespace VgramVps {

void BuildSettingsSection(
	Settings::Builder::SectionBuilder &builder,
	Settings::AyuBuilder::AyuSectionBuilder &ayu);

void ShowJobsWindow(not_null<Window::SessionController*> controller);
void ShowBackupWindow(not_null<Window::SessionController*> controller);
enum class CloudProvider { GoogleDrive, Dropbox, TeraBox };
void ConnectCloud(CloudProvider provider, Fn<void(QString)> done = {});
void ConnectAccount(not_null<Window::SessionController*> controller);

void StartClone(
	not_null<Window::SessionController*> controller,
	const CloneRequest &request);

// Safe to call from any thread.
void StartForward(
	not_null<Main::Session*> session,
	const ForwardRequest &request);

} // namespace VgramVps
