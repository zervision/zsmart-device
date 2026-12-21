#include "dev_scene_iq.h"
#include "dev_log.h"

#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sys/stat.h>

#include "ot_scene.h"
#include "scene_loadparam.h"

namespace hisilicon{namespace dev{

namespace {

std::mutex g_iq_mu;
std::string g_iq_dir;
bool g_iq_started = false;
scene_iq::state g_iq_state = scene_iq::state::not_started;
td_s32 g_iq_error = 0;

void set_failed(td_s32 err)
{
    g_iq_state = scene_iq::state::failed;
    g_iq_error = err;
}

bool file_exists(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

} // namespace

void scene_iq::set_dir(const std::string& dir)
{
    std::lock_guard<std::mutex> lock(g_iq_mu);
    g_iq_dir = dir;
}

bool scene_iq::start(ot_vi_pipe pipe)
{
    (void)pipe;
    std::lock_guard<std::mutex> lock(g_iq_mu);
    if (g_iq_started) {
        return true;
    }
    if (g_iq_dir.empty()) {
        DEV_WRITE_LOG_WARN("scene_iq: no iq dir configured, keep default ISP params");
        g_iq_state = scene_iq::state::disabled;
        g_iq_error = 0;
        return false;
    }
    const std::string entry = g_iq_dir + "/config_cfgaccess_hd.ini";
    if (!file_exists(entry)) {
        DEV_WRITE_LOG_WARN("scene_iq: %s not found, keep default ISP params", entry.c_str());
        g_iq_state = scene_iq::state::disabled;
        g_iq_error = 0;
        return false;
    }

    ot_scene_video_mode* video_mode =
        static_cast<ot_scene_video_mode*>(std::malloc(sizeof(ot_scene_video_mode)));
    ot_scene_param* scene_param =
        static_cast<ot_scene_param*>(std::malloc(sizeof(ot_scene_param)));
    if (!video_mode || !scene_param) {
        DEV_WRITE_LOG_ERROR("scene_iq: malloc scene param failed");
        std::free(video_mode);
        std::free(scene_param);
        set_failed(-1);
        return false;
    }

    set_dir_name(g_iq_dir.c_str());

    td_s32 ret = ot_scene_create_param(g_iq_dir.c_str(), scene_param, video_mode);
    if (ret != TD_SUCCESS) {
        DEV_WRITE_LOG_ERROR("scene_iq: load iq param from %s failed with %#x",
                            g_iq_dir.c_str(), ret);
        std::free(video_mode);
        std::free(scene_param);
        set_failed(ret);
        return false;
    }

    ret = ot_scene_init(scene_param);
    std::free(scene_param);
    if (ret != TD_SUCCESS) {
        DEV_WRITE_LOG_ERROR("scene_iq: ot_scene_init failed with %#x", ret);
        std::free(video_mode);
        set_failed(ret);
        return false;
    }

    /* 线性模式（index 0）：设备当前 WDR 关闭 / SC4336P 只支持 linear。 */
    ret = ot_scene_set_scene_mode(&video_mode->video_mode[0]);
    std::free(video_mode);
    if (ret != TD_SUCCESS) {
        DEV_WRITE_LOG_ERROR("scene_iq: ot_scene_set_scene_mode failed with %#x", ret);
        (void)ot_scene_deinit();
        set_failed(ret);
        return false;
    }

    /* 解暂停：启动动态调优线程（按 ISO/曝光切 3dnr / nr / drc / gamma …）。 */
    ret = ot_scene_pause(TD_FALSE);
    if (ret != TD_SUCCESS) {
        DEV_WRITE_LOG_ERROR("scene_iq: ot_scene_pause(resume) failed with %#x", ret);
        (void)ot_scene_deinit();
        set_failed(ret);
        return false;
    }

    g_iq_started = true;
    g_iq_state = scene_iq::state::ok;
    g_iq_error = 0;
    DEV_WRITE_LOG_INFO("scene_iq: loaded IQ params from %s", g_iq_dir.c_str());
    return true;
}

void scene_iq::stop()
{
    std::lock_guard<std::mutex> lock(g_iq_mu);
    if (!g_iq_started) {
        return;
    }
    (void)ot_scene_pause(TD_TRUE);
    td_s32 ret = ot_scene_deinit();
    if (ret != TD_SUCCESS) {
        DEV_WRITE_LOG_ERROR("scene_iq: ot_scene_deinit failed with %#x", ret);
    }
    g_iq_started = false;
    g_iq_state = scene_iq::state::not_started;
    g_iq_error = 0;
}

scene_iq::state scene_iq::status()
{
    std::lock_guard<std::mutex> lock(g_iq_mu);
    return g_iq_state;
}

td_s32 scene_iq::last_error()
{
    std::lock_guard<std::mutex> lock(g_iq_mu);
    return g_iq_error;
}

}}//namespace
