#include "dev_selfcheck.h"
#include "dev_chn.h"
#include "dev_venc.h"
#include "dev_scene_iq.h"
#include "dev_log.h"

#include <cstdio>

namespace hisilicon{namespace dev{
namespace {

std::string fmt_iq(scene_iq::state st,td_s32 err)
{
    switch(st)
    {
        case scene_iq::state::ok:
            return "ok";
        case scene_iq::state::disabled:
            return "disabled";
        case scene_iq::state::failed:
        {
            char buf[32];
            std::snprintf(buf,sizeof(buf),"fail(%#x)",err);
            return buf;
        }
        case scene_iq::state::not_started:
        default:
            return "not_started";
    }
}

} // namespace

selfcheck_result selfcheck::run(int32_t chn_id,bool audio_enabled)
{
    selfcheck_result r;

    auto chn_ptr = chn::get(chn_id);
    const bool vi_ok = chn_ptr && chn_ptr->video_input() && chn_ptr->vi_running();
    const bool venc_ok = chn_ptr && chn_ptr->venc_running();
    const int32_t vui_fail = venc::vui_failed_count();
    const bool vui_ok = venc_ok && vui_fail == 0;
    const bool capture_ok = venc::capture_running();
    const scene_iq::state iq_state = scene_iq::status();
    const bool iq_ok = iq_state == scene_iq::state::ok ||
                       iq_state == scene_iq::state::disabled;
    const bool audio_ok = !audio_enabled || venc::audio_ready();

    char buf[256];
    std::snprintf(buf,sizeof(buf),
                  "vi_isp=%s venc=%s vui=%s scene_iq=%s audio=%s capture=%s",
                  vi_ok ? "ok" : "fail",
                  venc_ok ? "ok" : "fail",
                  vui_ok ? "ok" : (venc_ok ? "fail" : "-"),
                  fmt_iq(iq_state,scene_iq::last_error()).c_str(),
                  audio_enabled ? (audio_ok ? "ok" : "fail") : "off",
                  capture_ok ? "ok" : "fail");
    r.summary = buf;
    r.ok = vi_ok && venc_ok && vui_ok && capture_ok;
    r.degraded = r.ok && (!iq_ok || !audio_ok);

    if(r.ok && !r.degraded)
    {
        DEV_WRITE_LOG_INFO("selfcheck: %s",r.summary.c_str());
    }
    else if(r.ok)
    {
        DEV_WRITE_LOG_WARN("selfcheck: DEGRADED %s",r.summary.c_str());
    }
    else
    {
        DEV_WRITE_LOG_ERROR("selfcheck: FAILED %s",r.summary.c_str());
    }
    return r;
}

}}//namespace
