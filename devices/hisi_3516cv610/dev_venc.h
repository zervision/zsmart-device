#ifndef dev_venc_include_h
#define dev_venc_include_h

#include "dev_std.h"
#include <atomic>
#include <stream_observer.h>
#include "dev_aenc.h"

namespace hisilicon{namespace dev{


    class venc;
    typedef std::shared_ptr<venc> venc_ptr;

    /** 编码器运行期统计（厂商无关字段，由 venc 适配层按 payload type 取）。 */
    struct venc_run_stats
    {
        int32_t mean_qp{-1};
        int32_t pic_bytes{0};
        int32_t discard_pics{0};
    };

    class venc
        :public ipc_mini::util::stream_obj
        ,public ipc_mini::util::stream_post
        ,public std::enable_shared_from_this<venc>
    {
        public:
            venc(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc();

            bool prepare();
            bool start();
            bool resume();
            void pause();
            void stop();
            bool running() const;
            /** 当前通道 VUI 色彩信息是否已成功写入（prepare 时）。 */
            bool vui_ok() const;
            /** 所有存活 venc 通道中 VUI 写入失败的个数。 */
            static int32_t vui_failed_count();
            /** 音频采集（AENC）是否已就绪。 */
            static bool audio_ready();
            ot_venc_chn venc_chn();
            int32_t venc_fd();
            int32_t venc_w();
            int32_t venc_h();
            int32_t venc_fr();
            int32_t svc_enable();
            virtual void process_video_stream(ot_venc_stream* pstream) = 0;
            void process_audio_stream(ot_audio_stream* pstream);

            bool request_i_frame();

            /** 在线更新码率/帧率（H264/H265 CBR/AVBR），不停流。fps<=0 表示不改。 */
            bool update_rc(int32_t bitrate_kbps,int32_t fps);

            /** 查询编码器运行期统计（平均 QP / 最近帧字节 / 丢帧）。 */
            bool query_stats(venc_run_stats* out) const;

            bool enable_debreath_effect(bool enable,int32_t strength0,int32_t strength1);
            bool enable_intra_refresh(bool enable,int32_t mode,int32_t refresh_num,int32_t request_i_qp);
            
            static bool start_capture();
            static void stop_capture();
            static bool capture_running();

            static bool init();
            static void release();

            static bool get_audio_info(uint8_t* pacode,uint32_t* psample_rate,uint8_t* pbit_width,uint8_t* pchn_cnt);
            static bool enable_audio(bool enable,bool is_mic,const char* name);

        protected:
            static void on_capturing();
            /** 写入码流色彩信息（VUI）：ISP CSC 输出 BT.709 全范围，需在 VUI 里声明，
             *  否则 WebRTC/浏览器按 limited range 解码导致颜色过艳/发闷。 */
            virtual bool apply_vui();

        private:
            bool bind_source();
            void unbind_source();

        protected:
            int32_t m_venc_w;
            int32_t m_venc_h;
            int32_t m_src_fr;
            int32_t m_venc_fr;
            ot_venc_chn_attr m_venc_chn_attr;
            ot_venc_chn m_venc_chn;
            ot_vpss_grp m_vpss_grp;
            ot_vpss_chn m_vpss_chn;
            int32_t m_venc_fd;
            int32_t m_svc_enable;
            ot_venc_chn m_src_venc_chn; 
            bool m_created{false};
            bool m_running{false};
            bool m_bound{false};
            bool m_vui_ok{true};

            static std::atomic_bool g_is_capturing;
            static std::atomic<int32_t> g_vui_failed;
            static std::thread g_capture_thread;
            static std::list<venc_ptr> g_vencs;
            static aenc_ptr g_aenc_ptr;
    };

    class venc_h264
        :public venc
    {
        public:
            venc_h264(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h264();

            virtual void process_video_stream(ot_venc_stream* pstream);

        protected:
            virtual bool apply_vui();
    };

    class venc_h264_cbr
        :public venc_h264
    {
        public:
            venc_h264_cbr(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t bitrate,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h264_cbr();

        protected:
            int32_t m_bitrate;
    };
    
    class venc_h264_avbr
        :public venc_h264
    {
        public:
            venc_h264_avbr(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t max_bitrate,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h264_avbr();

        protected:
            int32_t m_max_bitrate;
    };

    class venc_h265
        :public venc
    {
        public:
            venc_h265(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h265();

            virtual void process_video_stream(ot_venc_stream* pstream);

        protected:
            virtual bool apply_vui();
    };

    class venc_h265_cbr
        :public venc_h265
    {
        public:
            venc_h265_cbr(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t bitrate,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h265_cbr();

        protected:
            int32_t m_bitrate;
    };

    class venc_h265_avbr
        :public venc_h265
    {
        public:
            venc_h265_avbr(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t max_bitrate,int32_t svc_enable,ot_venc_chn src_venc_chn);
            virtual ~venc_h265_avbr();

        protected:
            int32_t m_max_bitrate;
    };

    class venc_jpg
        :public venc
    {
        public:
            venc_jpg(int32_t chn,int32_t stream,int32_t w,int32_t h,int32_t src_fr,int32_t venc_fr,ot_vpss_grp vpss_grp,ot_vpss_chn vpss_chn,int32_t quality);
            virtual ~venc_jpg();

            virtual void process_video_stream(ot_venc_stream* pstream);
    };

}}//namespace

#endif


