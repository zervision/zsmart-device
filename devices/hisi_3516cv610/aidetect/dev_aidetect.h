#ifndef dev_aidetect_include_h
#define dev_aidetect_include_h

#include "dev_svp.h"
#include "dev_std.h"
#include "dev_vi.h"
#include "dev_vi_isp.h"
#include "ss_mpi_aidetect.h"

#include <atomic>
#include <string>
#include <thread>
#include <vector>

namespace hisilicon{namespace dev{

/**
 * HiSilicon AIComponent 预训练检测后端（ss_mpi_aidetect）。
 * 支持多个模型并行（每个模型一条 aidetect 通道 + 一条 VPSS 通道），
 * 例如 det_hv_hor（人/车）+ det_pet_hor（宠物）。输出统一映射到
 * COCO 类别号（person=0 / bicycle=1 / car=2 / motorcycle=3 / pet=15）。
 */
class aidetect : public svp_detector
{
    public:
        aidetect(int32_t chn,int32_t stream,std::shared_ptr<vi> vi_ptr,
                 const std::vector<std::string>& model_paths);
        ~aidetect() override;

        bool start(ot_venc_chn svc_venc_chn) override;
        void stop() override;

        int32_t venc_w() override;
        int32_t venc_h() override;

        void set_detection_hook(
            std::function<void(const svp_npu_rect_info_t&)> hook) override;

    private:
        struct ModelCtx
        {
            std::string path;
            ot_aidetect_chn chn{0};
            bool chn_created{false};
            ot_aidetect_model_info info{};
            ot_vpss_chn vpss_chn{0};
            bool vpss_created{false};
            ot_vpss_chn_attr vpss_attr{};
            ot_vb_pool pool{OT_VB_INVALID_POOL_ID};
            ot_aidetect_result_array result{};
            bool result_inited{false};
        };

        bool start_model(ModelCtx& m, size_t index);
        void stop_model(ModelCtx& m);
        bool create_vb_pool(ModelCtx& m);
        void destroy_vb_pool(ModelCtx& m);
        void init_result(ModelCtx& m);
        void clear_result(ModelCtx& m);
        void free_result(ModelCtx& m);
        void merge_result(ModelCtx& m, td_u32 frame_w, td_u32 frame_h,
                          svp_npu_rect_info_t* rect_info);
        void draw_rects(const ot_video_frame_info* frame,
                        const svp_npu_rect_info_t* rect_info);
        void on_process();
        void on_venc_process();
        void process_video_stream(ot_venc_stream* pstream);

        std::shared_ptr<vi> m_vi_ptr;
        std::vector<ModelCtx> m_models;
        std::atomic<bool> m_is_start{false};
        ot_vpss_grp m_vpss_grp{0};
        ot_venc_chn m_venc_chn{-1};
        ot_venc_chn_attr m_venc_chn_attr{};
        std::thread m_thread;
        std::thread m_venc_thread;
        std::function<void(const svp_npu_rect_info_t&)> m_detection_hook;
};

}}//namespace

#endif
