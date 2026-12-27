#ifndef dev_osd_include_h
#define dev_osd_include_h

#include "dev_std.h"
#include <atomic>
#include <string>

namespace hisilicon{namespace dev{

    /** 时间/名称 OSD 的显示选项（与 config::TimeOsdConfig 一一对应）。 */
    struct time_osd_options
    {
        bool enable{false};
        int32_t x{32};
        int32_t y{32};
        int32_t name_x{-1};   /* 通道名称位置；<0 表示自动贴右下角 */
        int32_t name_y{-1};
        int32_t font_size{32};
        bool show_name{false};
        std::string name;
        bool show_date{true};
        bool show_week{false};
        bool show_time{true};
        std::string color{"white"}; /* white | black */
    };

    class osd
    {
        public:
            osd(int32_t x,int32_t y,int32_t font_size,ot_venc_chn venc_h);

            virtual ~osd();

            static bool init();
            static void release();

            /** 帧尺寸：用于把叠加层位置限制在画面内；需在 start 前设置。 */
            void set_frame_size(int32_t w,int32_t h);

            virtual bool start();
            virtual void stop();

        protected:
            int32_t m_x;
            int32_t m_y;
            int32_t m_frame_w{0};
            int32_t m_frame_h{0};
            int32_t m_font_size;
            ot_rgn_handle m_rgn_h;
            ot_venc_chn m_venc_h;
            ot_rgn_chn_attr m_rgn_chn_attr;
            ot_rgn_attr m_rgn_attr;
            std::atomic<bool> m_is_start{false};
            int16_t m_font_bg_color;
            int16_t m_font_fg_color;
            int16_t m_font_outline_color;
    };

    class osd_date
        :public osd
    {
        public:
            explicit osd_date(const time_osd_options& opt,ot_venc_chn venc_h);
            virtual ~osd_date();

            virtual bool start() override;
            virtual void stop() override;

        protected:
            void on_refresh();
            /** 按显示开关拼一行文字（名称 日期 星期 时间）。 */
            std::string compose_text(const struct tm& cur) const;

            time_osd_options m_opt;
            std::thread m_thd;
            char m_last_date_str[128];
    };

    class osd_name
        :public osd
    {
        public:
            osd_name(int32_t x,int32_t y,int32_t font_size,ot_venc_chn venc_h,const char* name,
                     const std::string& color = "white");
            virtual ~osd_name();

            virtual bool start() override;
            virtual void stop() override;

        protected:
            std::string m_name;
    };

}}//namespace

#endif
