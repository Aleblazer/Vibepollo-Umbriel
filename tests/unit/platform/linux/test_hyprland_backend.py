"""Execute the complete production backend selector with inert capture/session edges."""
import pathlib
import subprocess
import sys
import tempfile

root = pathlib.Path(sys.argv[1]).resolve()
compiler = sys.argv[2] if len(sys.argv) > 2 else 'g++'
source = (root / 'src/platform/linux/display_backend.cpp').read_text()
source = '\n'.join(line for line in source.splitlines() if not line.lstrip().startswith('#include'))
# Keep the production virtual interface and capability shape; only external
# data structures/capture discovery and KScreen manager are deterministic.
interface = (root / 'src/platform/linux/display_backend.h').read_text()
interface = '\n'.join(line for line in interface.splitlines() if not line.lstrip().startswith(('#include', '#pragma')))
program = r'''
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>
#include "src/hdr_stream_policy.h"
#include "src/platform/linux/umbriel_virtual_output.h"
std::ostringstream logged;
#define BOOST_LOG(level) logged
namespace display_device {
enum class DeviceEnumerationDetail { Full };
struct EnumeratedDevice { std::string m_device_id, m_display_name, m_friendly_name; };
using EnumeratedDeviceList = std::vector<EnumeratedDevice>;
std::string toJson(const EnumeratedDeviceList&, std::nullopt_t) { return "[]"; }
}
namespace config {
struct video_t {
 enum class virtual_display_mode_e { disabled, per_client, shared };
 enum class virtual_display_layout_e { exclusive, extended };
 virtual_display_mode_e virtual_display_mode=virtual_display_mode_e::disabled;
 virtual_display_layout_e virtual_display_layout=virtual_display_layout_e::extended;
 bool umbriel_resize_on_resume=false;
 std::string output_name;
 bool rtx_hdr=false, runtime_rtx_hdr_override=false;
 struct { std::vector<std::string> virtual_display_outputs={"Reserved-1"}; } dd;
};
inline video_t video;
inline std::optional<std::string> runtime_output;
inline std::string get_active_output_name() { return runtime_output.value_or(video.output_name); }
}
namespace rtsp_stream {
struct launch_session_t {
 bool virtual_display=false, virtual_display_failed=false, client_requests_virtual_display=false;
 bool virtual_display_recreated_on_demand=true, virtual_display_needs_resume_apply=true;
 bool hdr=false, force_sdr=false, prefer_sdr_10bit=false;
 std::optional<bool> client_virtual_display_override;
 std::optional<config::video_t::virtual_display_mode_e> virtual_display_mode_override;
 std::string virtual_display_device_id="old";
 std::optional<std::chrono::steady_clock::time_point> virtual_display_ready_since=std::chrono::steady_clock::time_point {std::chrono::seconds {3}};
 int width=2184, height=1968, fps=120;
 std::string client_name="client";
 struct resolution_override_t { int width, height; };
 std::optional<resolution_override_t> resolution_override;
 std::optional<config::video_t::virtual_display_layout_e> virtual_display_layout_override;
 std::optional<bool> virtual_display_hdr_enabled=true;
 std::optional<std::string> output_name_override;
};
std::uint32_t effective_display_refresh_millihz(const launch_session_t& session) { return session.fps * 1000; }
bool effective_hdr_requested(const launch_session_t& session) {
 return session.hdr && !session.force_sdr && !session.prefer_sdr_10bit;
}
bool hdr_capture_required(const launch_session_t& session, const config::video_t& video_config) {
 return video::hdr_stream_policy::requires_hdr_source(
   effective_hdr_requested(session), video_config.runtime_rtx_hdr_override && video_config.rtx_hdr);
}
}
namespace platf {
namespace linux_umbriel {
int constructions=0;
std::vector<std::string> umbriel_log;
std::optional<active_t> journal;
std::set<std::string> connected;
bool hdr_on=false;
stream_outputs_t &stream_outputs() {
 static stream_outputs_t outputs = [] {
  ++constructions;
  operations_t ops;
  ops.connector_free=[](const std::string& c){ return !connected.contains(c); };
  ops.request_mode=[](const std::string& c,std::uint32_t w,std::uint32_t h,std::uint32_t r){ umbriel_log.push_back("mode "+c+" "+mode_value(w,h,r)); return true; };
  ops.set_connected=[](const std::string& c,bool on){ umbriel_log.push_back((on?"connect ":"disconnect ")+c); if(on) connected.insert(c); else connected.erase(c); return true; };
  ops.list_outputs=[]() -> std::optional<std::vector<output_t>> {
   std::vector<output_t> list {{"DP-2","LG SDQHD",true,0,0,2560,2560,2880,59982,{}}};
   for(const auto& c : connected) list.push_back({c,"VBS "+c,true,6400,0,2184,2184,1968,120000,{{2184,1968,120000},{1920,1080,120000}},hdr_on});
   return list; };
  ops.set=[](const std::string& n,const std::string& k,const std::string& v){ umbriel_log.push_back("set "+n+" "+k+" "+v); if(k=="hdr") hdr_on=v=="on"; return true; };
  ops.unset=[](const std::string& n,const std::string& k){ umbriel_log.push_back("unset "+n+" "+k); if(k=="hdr") hdr_on=false; return true; };
  ops.sleep=[](std::chrono::milliseconds){};
  ops.record=[](const active_t& a){ journal=a; };
  return stream_outputs_t {ops, {[]{ return journal; }, []{ journal.reset(); }}, []{ return std::vector<std::string> {"Virtual-1","Virtual-2"}; }};
 }();
 return outputs;
}
}
std::vector<std::string> outputs={"/dev/dri/card0:Virtual-1", "DP-1", "Reserved-1", "DP-2"};
std::vector<std::string> display_names() { return outputs; }
namespace linux_private_display {
int mutations=0;
struct prepared { bool active; std::string output_name, error; };
prepared prepare_session(rtsp_stream::launch_session_t&, bool, bool) { ++mutations; return {true,"Virtual-1",{}}; }
bool is_kernel_output(const std::string& name) { return name=="Virtual-1"; }
std::vector<std::string> pool={"Virtual-1","Virtual-2"};
std::vector<std::string> kms_desktop_connector_pool() { return pool; }
bool capable() { return true; } bool ready() { return true; } bool hdr_capable() { return true; }
std::optional<display_device::EnumeratedDeviceList> enumerate_devices(display_device::DeviceEnumerationDetail) { return {}; }
bool initialize() { ++mutations; return true; }
bool apply_session(rtsp_stream::launch_session_t&) { ++mutations; return true; }
bool revert() { ++mutations; return true; }
bool reset_persistence() { ++mutations; return true; }
void schedule_revert(std::chrono::milliseconds,std::string) { ++mutations; }
void cancel_scheduled_revert() { ++mutations; }
}
}
'''
program += interface + '\n' + (root / 'src/platform/linux/session_backend.h').read_text().replace('#pragma once', '') + '\n' + source
program += r'''
int main() {
 using namespace platf;
 unsetenv("VIBEPOLLO_MACHINE_HOST");
 setenv("VIBEPOLLO_SESSION_BACKEND","hyprland-kms",1);
 assert(!linux_display::kms_desktop_session());
 assert(std::string(linux_display::backend().capabilities().backend_name)=="kscreen-vkms");
 setenv("VIBEPOLLO_MACHINE_HOST","1",1);
 auto& backend=linux_display::backend();
 assert(!backend.capabilities().independent_outputs);
 assert(std::string(backend.capabilities().backend_name)=="hyprland-kms-physical-sdr");
 const auto devices=backend.enumerate_devices(display_device::DeviceEnumerationDetail::Full);
 assert(devices && devices->size()==2 && devices->front().m_device_id=="DP-1");
 assert(backend.capture_target("")=="__unsupported-kms-desktop-output__");
 const std::string unset_output_error="Hyprland KMS capture requires output_name set to an enabled physical SDR connector, for example DP-2";
 assert(logged.str()==unset_output_error);
 // Repeated probes of the same unresolved value log nothing further.
 assert(backend.capture_target("")=="__unsupported-kms-desktop-output__");
 assert(logged.str()==unset_output_error);
 // With no output selected, even an enabled physical connector is refused.
 assert(backend.capture_target("DP-2")=="__unsupported-kms-desktop-output__");
 config::video.output_name="DP-2"; logged.str("");
 assert(backend.capture_target("DP-2")=="DP-2" && logged.str().empty());
 for(const auto& name : {"0","Virtual-1","/dev/dri/card0:Virtual-1","Reserved-1","missing"})
   assert(backend.capture_target(name)=="__unsupported-kms-desktop-output__");
 // Reselection after the selected output powers off offers another physical
 // output first; capture must stay on the selected one instead of moving.
 logged.str("");
 assert(backend.capture_target("DP-1")=="__unsupported-kms-desktop-output__");
 const std::string stay_warning="Hyprland KMS capture stays on output [DP-2] and will not switch to [DP-1]; waiting for it to return";
 assert(logged.str()==stay_warning);
 assert(backend.capture_target("DP-1")=="__unsupported-kms-desktop-output__" && logged.str()==stay_warning);
 // A session override pins the target the same way the configured name does.
 config::runtime_output="DP-1";
 assert(backend.capture_target("DP-1")=="DP-1" && backend.capture_target("DP-2")=="__unsupported-kms-desktop-output__");
 config::runtime_output.reset();
 // A successful capture rearms the report, so a second outage is logged too.
 assert(backend.capture_target("DP-2")=="DP-2"); logged.str("");
 assert(backend.capture_target("DP-1")=="__unsupported-kms-desktop-output__" && logged.str()==stay_warning);
 config::video.output_name="missing"; logged.str("");
 assert(backend.capture_target("missing")=="__unsupported-kms-desktop-output__");
 assert(logged.str()=="Hyprland KMS output [missing] is not an enabled physical connector; set output_name to one that is");
 config::video.output_name.clear();
 rtsp_stream::launch_session_t session;
 assert(!backend.prepare_session(session,true,true).error.empty());
 session.output_name_override="DP-1";
 auto result=backend.prepare_session(session,true,true);
 assert(result.error.empty() && !result.owns_output && result.output_name=="DP-1");
 assert(session.output_name_override=="DP-1" && session.virtual_display_device_id.empty());
 assert(!session.virtual_display_ready_since && !session.virtual_display_hdr_enabled);
 assert(!session.virtual_display_needs_resume_apply);
 config::video.output_name="DP-2"; session={};
 assert(backend.prepare_session(session,true,true).output_name=="DP-2");
 config::video.output_name.clear();
 assert(backend.initialize() && backend.apply_session(session) && backend.revert());
 backend.schedule_revert({},"disconnect"); backend.cancel_scheduled_revert();
 assert(!backend.reset_persistence() && !linux_private_display::mutations);
 // Hyprland never reaches the Umbriel output manager.
 assert(!linux_umbriel::constructions);
 for(int trigger=0;trigger<4;++trigger) {
   session={};
   if(trigger==0) session.virtual_display=true;
   if(trigger==1) session.client_requests_virtual_display=true;
   if(trigger==2) session.virtual_display_mode_override=config::video_t::virtual_display_mode_e::shared;
   if(trigger==3) session.hdr=true;
   assert(!backend.prepare_session(session,true,true).error.empty());
 }
 config::video.rtx_hdr=true;
 session={}; session.hdr=true; session.output_name_override="DP-1";
 assert(!backend.prepare_session(session,true,true).error.empty());
 config::video.runtime_rtx_hdr_override=true;
 session={}; session.hdr=true; session.output_name_override="DP-1";
 assert(backend.prepare_session(session,true,true).error.empty());
 assert(!session.virtual_display_hdr_enabled);
 config::video.rtx_hdr=false;
 session={}; session.output_name_override="missing";
 assert(!backend.prepare_session(session,true,true).error.empty());
 outputs={"/dev/dri/card0:Virtual-1"}; session={};
 assert(!backend.prepare_session(session,true,true).error.empty());
 assert(backend.capture_target("")=="__unsupported-kms-desktop-output__");
 // Umbriel shares the same physical-SDR subset under its own name.
 setenv("VIBEPOLLO_SESSION_BACKEND","umbriel-kms",1);
 assert(&linux_display::backend()==&backend && linux_display::kms_desktop_session());
 assert(std::string(backend.capabilities().backend_name)=="umbriel-kms-physical-sdr");
 // Umbriel advertises HDR-capable stream outputs while managed connectors exist.
 assert(backend.capabilities().independent_outputs && backend.capabilities().independent_outputs_ready);
 assert(backend.capabilities().independent_outputs_hdr);
 linux_private_display::pool.clear();
 assert(backend.capabilities().independent_outputs && !backend.capabilities().independent_outputs_ready);
 assert(!backend.capabilities().independent_outputs_hdr);
 linux_private_display::pool={"Virtual-1","Virtual-2"};
 outputs={"Virtual-1", "DP-1", "Reserved-1", "DP-2"};
 // A stale journal from a host that stopped without releasing is undone first.
 linux_umbriel::journal=linux_umbriel::active_t {"Virtual-2","VBS Virtual-2",{{"VBS Virtual-2","position"},{"LG SDQHD","enabled"}}};
 assert(backend.initialize());
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"unset LG SDQHD enabled","unset VBS Virtual-2 position","disconnect Virtual-2"}));
 assert(!linux_umbriel::journal); linux_umbriel::umbriel_log.clear();
 // A virtual request hot-plugs a connector at the client mode and pins capture to it.
 session={}; session.virtual_display=true; session.resolution_override={{1920,1080}};
 result=backend.prepare_session(session,true,true);
 assert(result.error.empty() && result.owns_output && result.output_name=="Virtual-1");
 assert(session.virtual_display && !session.virtual_display_failed && session.virtual_display_device_id=="Virtual-1");
 assert(session.output_name_override=="Virtual-1" && session.virtual_display_ready_since && session.virtual_display_hdr_enabled==false);
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"connect Virtual-1","mode Virtual-1 1920x1080@120",
   "set VBS Virtual-1 position 2560,0","set VBS Virtual-1 mode 1920x1080@120"}));
 assert(linux_umbriel::journal && linux_umbriel::journal->overrides.size()==2);
 // The stream output is a capture target only while it is active and selected.
 config::runtime_output="Virtual-1";
 assert(backend.capture_target("Virtual-1")=="Virtual-1" && backend.capture_target("DP-2")=="__unsupported-kms-desktop-output__");
 assert(backend.capture_target("Reserved-1")=="__unsupported-kms-desktop-output__");
 // A second session while another streams shares the output at its mode.
 linux_umbriel::umbriel_log.clear(); session={}; session.client_requests_virtual_display=true;
 assert(backend.prepare_session(session,false,true).output_name=="Virtual-1" && linux_umbriel::umbriel_log.empty());
 // So does a resume with display changes disabled, or in shared mode.
 session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,true,false).output_name=="Virtual-1" && linux_umbriel::umbriel_log.empty());
 // umbriel_resize_on_resume lets that resume move the output; another
 // streaming session or shared mode still keep it.
 config::video.umbriel_resize_on_resume=true;
 session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,false,false).output_name=="Virtual-1" && linux_umbriel::umbriel_log.empty());
 session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,true,false).output_name=="Virtual-1");
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"mode Virtual-1 2184x1968@120"}));
 config::video.umbriel_resize_on_resume=false;
 linux_umbriel::umbriel_log.clear();
 session={}; session.virtual_display=true; session.resolution_override={{1920,1080}};
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1");
 linux_umbriel::umbriel_log.clear();
 session={}; session.virtual_display=true; session.virtual_display_mode_override=config::video_t::virtual_display_mode_e::shared;
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1" && linux_umbriel::umbriel_log.empty());
 // A resume at another size with nothing streaming moves the output to it.
 session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1");
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"mode Virtual-1 2184x1968@120"}));
 assert(session.output_name_override=="Virtual-1" && linux_umbriel::connected.size()==1);
 // Asking again at the same size changes nothing.
 linux_umbriel::umbriel_log.clear(); session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1" && linux_umbriel::umbriel_log.empty());
 // A reconnect cancels a scheduled removal; an unchanged schedule removes it.
 backend.schedule_revert(std::chrono::milliseconds {20},"stream-end delay"); backend.cancel_scheduled_revert();
 std::this_thread::sleep_for(std::chrono::milliseconds {100});
 assert(linux_umbriel::umbriel_log.empty() && linux_umbriel::connected.contains("Virtual-1"));
 backend.schedule_revert(std::chrono::milliseconds {20},"stream-end delay");
 for(int wait=0;wait<200 && linux_umbriel::connected.contains("Virtual-1");++wait) std::this_thread::sleep_for(std::chrono::milliseconds {10});
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"unset VBS Virtual-1 mode","unset VBS Virtual-1 position","disconnect Virtual-1"}));
 assert(!linux_umbriel::journal);
 assert(backend.capture_target("Virtual-1")=="__unsupported-kms-desktop-output__");
 config::runtime_output.reset();
 // Exclusive layout disables the physical outputs; revert restores them.
 linux_umbriel::umbriel_log.clear(); session={}; session.virtual_display=true;
 session.virtual_display_layout_override=config::video_t::virtual_display_layout_e::exclusive;
 assert(backend.prepare_session(session,true,true).owns_output);
 assert(linux_umbriel::umbriel_log.back()=="set LG SDQHD enabled false");
 linux_umbriel::umbriel_log.clear();
 assert(backend.revert() && linux_umbriel::umbriel_log.front()=="unset LG SDQHD enabled" && linux_umbriel::connected.empty());
 assert(backend.revert());  // nothing left to undo
 // An HDR request switches the stream output to HDR once Umbriel confirms it.
 linux_umbriel::umbriel_log.clear(); session={}; session.virtual_display=true; session.hdr=true;
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1" && session.virtual_display_hdr_enabled==true);
 assert(linux_umbriel::umbriel_log.back()=="set VBS Virtual-1 hdr on" && linux_umbriel::stream_outputs().hdr_connector()=="Virtual-1");
 // Another session cannot share it in SDR; the owner can switch it back.
 session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,false,true).error.find("is streaming in HDR")!=std::string::npos);
 assert(session.virtual_display_failed && linux_umbriel::connected.contains("Virtual-1"));
 linux_umbriel::umbriel_log.clear(); session={}; session.virtual_display=true;
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1" && session.virtual_display_hdr_enabled==false);
 // Same size, so only HDR changes: no mode admission, no reconnect.
 assert((linux_umbriel::umbriel_log==std::vector<std::string> {"set VBS Virtual-1 hdr off"}));
 assert(!linux_umbriel::stream_outputs().hdr_connector());
 linux_umbriel::umbriel_log.clear();
 assert(backend.revert() && linux_umbriel::umbriel_log.front()=="unset VBS Virtual-1 hdr" && !linux_umbriel::hdr_on);
 // HDR alone selects a stream output: clients send nothing when their virtual
 // display option is off, and a physical output cannot be captured in HDR.
 config::video.output_name="DP-2";
 linux_umbriel::umbriel_log.clear(); session={}; session.hdr=true;
 session.virtual_display_layout_override=config::video_t::virtual_display_layout_e::exclusive;
 result=backend.prepare_session(session,true,true);
 assert(result.error.empty() && result.owns_output && result.output_name=="Virtual-1");
 assert(session.virtual_display && session.virtual_display_hdr_enabled==true);
 assert(linux_umbriel::umbriel_log.back()=="set VBS Virtual-1 hdr on");
 // Resuming it with HDR off keeps the output while DP-2 is switched off, in SDR.
 outputs={"Virtual-1", "DP-1"}; session={};
 assert(backend.prepare_session(session,true,false).error.find("is streaming in HDR")!=std::string::npos);
 session={};
 assert(backend.prepare_session(session,true,true).output_name=="Virtual-1" && session.virtual_display_hdr_enabled==false);
 // With DP-2 on (extended layout) an SDR request still gets DP-2.
 outputs={"Virtual-1", "DP-1", "Reserved-1", "DP-2"}; session={};
 assert(backend.prepare_session(session,true,true).output_name=="DP-2" && !session.virtual_display);
 assert(backend.revert() && linux_umbriel::connected.empty());
 // It is not created beside another session's physical capture, or when the
 // client or its settings chose a physical display, or without a connector.
 session={}; session.hdr=true;
 assert(!backend.prepare_session(session,false,true).error.empty() && linux_umbriel::connected.empty());
 session={}; session.hdr=true; session.client_virtual_display_override=false;
 assert(!backend.prepare_session(session,true,true).error.empty() && linux_umbriel::connected.empty());
 session={}; session.hdr=true; session.virtual_display_mode_override=config::video_t::virtual_display_mode_e::disabled;
 assert(!backend.prepare_session(session,true,true).error.empty() && linux_umbriel::connected.empty());
 linux_private_display::pool.clear(); session={}; session.hdr=true;
 assert(!backend.prepare_session(session,true,true).error.empty() && linux_umbriel::connected.empty());
 linux_private_display::pool={"Virtual-1","Virtual-2"};
 // 10-bit SDR and forced SDR are not HDR capture and stay physical.
 session={}; session.hdr=true; session.prefer_sdr_10bit=true;
 assert(backend.prepare_session(session,true,true).output_name=="DP-2");
 session={}; session.hdr=true; session.force_sdr=true;
 assert(backend.prepare_session(session,true,true).output_name=="DP-2" && linux_umbriel::connected.empty());
 config::video.output_name.clear();
 // HDR capture of a chosen physical output stays refused.
 session={}; session.output_name_override="DP-1"; session.hdr=true;
 assert(backend.prepare_session(session,true,true).error.starts_with("Umbriel KMS supports SDR capture only"));
 assert(linux_umbriel::connected.empty());
 outputs={"/dev/dri/card0:Virtual-1"};
 session={}; session.output_name_override="DP-2";
 assert(backend.prepare_session(session,true,true).error.starts_with("Umbriel KMS requires"));
 setenv("VIBEPOLLO_SESSION_BACKEND","umbriel",1);
 assert(!linux_display::kms_desktop_session());
 setenv("VIBEPOLLO_SESSION_BACKEND","kwin",1);
 assert(linux_display::backend().capabilities().independent_outputs);
 assert(linux_display::backend().initialize() && linux_private_display::mutations==1);
 std::cout << "PASS: production Hyprland and Umbriel physical output selection, Umbriel stream outputs with journaled recovery and delayed removal, no KScreen mutation and KWin fallback\n";
}
'''
with tempfile.TemporaryDirectory() as directory:
    path = pathlib.Path(directory)
    (path / 'backend.cpp').write_text(program)
    subprocess.run([compiler, '-std=c++23', '-Wall', '-Wextra', '-Werror', '-I', str(root),
                    str(path / 'backend.cpp'), '-o', str(path / 'backend')], check=True)
    subprocess.run([str(path / 'backend')], check=True)
