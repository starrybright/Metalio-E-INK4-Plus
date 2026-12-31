#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <zlib.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "config.h"
#include "sysmgmt/storage/user_config.h"
#include "sysmgmt/tasks/task_executor.h"
#include "assets/lang_app_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_charging.h"
#include "assets/lang_config.h"
#include "assets/lang_haptic.h"
#include "assets/lang_log.h"
#include "assets/lang_network.h"
#include "assets/lang_pixel.h"
#include "assets/lang_reading.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "assets/lang_wallpaper.h"
#include "assets/lang_workbuddy.h"
#include "infra/storage/settings.h"
#include "business/weather/weather_cache.h"
#include "ui_language_data.h"

#define TAG "Lang"

static std::mutex s_language_persist_mutex;       // 保护最新保存请求与工作任务归属
static const char* s_pending_language = nullptr;  // 仅借用规范化后的静态语言代码
static bool s_language_writer = false;            // 同时只运行一个语言保存任务

// 语言目录为四栏 X(name, zh, en, tw)；建置期由 pack_ui_languages.py 打包
// zh/en/tw 三语（zlib），运行时解压至 PSRAM。俄文不打包：GLOBAL 不启用
// ru 选项且字型包无西里尔字母，ru-RU 一律回退 en-US（见 LangIndex）。
#define LANG_ONLINE_STORE_STRINGS(X) \
    X(STORE_FETCHING, "正在获取商店应用…", "Fetching store apps…", "正在取得商店應用程式…") \
    X(STORE_FETCHING_DETAIL, "正在获取应用详情…", "Fetching app details…", "正在取得應用程式詳情…") \
    X(STORE_OFFLINE_INSTALLED, "无法连接应用商店，已安装应用仍可使用", "Cannot connect to App Store. Installed apps are still available.", "無法連線App 商店，已安裝應用程式仍可使用") \
    X(STORE_NO_INSTALLED, "暂无已安装应用", "No installed apps", "尚無已安裝應用程式") \
    X(STORE_EMPTY, "暂无可用应用", "No apps available", "尚無可用應用程式") \
    X(STORE_QUEUED, "等待安装", "Queued", "等待安裝") \
    X(STORE_CANCELLING, "正在取消", "Cancelling", "正在取消") \
    X(STORE_VERIFYING, "正在校验…", "Verifying…", "正在驗證…") \
    X(STORE_INSTALLING, "正在安装…", "Installing…", "正在安裝…") \
    X(STORE_INSTALLED_DONE, "应用已安装", "App installed", "應用程式已安裝") \
    X(STORE_UPDATED, "应用已更新", "App updated", "應用程式已更新") \
    X(STORE_CAT_OFFICIAL, "官方推荐", "Official", "官方推薦") \
    X(STORE_CAT_RECOMMEND, "推荐", "Recommended", "推薦") \
    X(STORE_CAT_NOT_INSTALLED, "未安装", "Not installed", "未安裝") \
    X(STORE_CAT_GAME, "游戏", "Games", "遊戲") \
    X(STORE_CAT_OFFICE, "办公", "Office", "辦公") \
    X(STORE_CAT_PUZZLE, "益智", "Puzzle", "益智") \
    X(STORE_CAT_FOCUS, "专注", "Focus", "專注") \
    X(STORE_CAT_TREND, "潮流", "Trend", "潮流") \
    X(STORE_TITLE, "应用商店", "App Store", "App 商店") \
    X(STORE_INSTALL, "安装", "Install", "安裝") \
    X(STORE_UPDATE, "更新", "Update", "更新") \
    X(STORE_CHECK_UPDATE, "检查更新", "Check for updates", "檢查更新") \
    X(STORE_UPDATE_CONFIRM_FMT, "发现新版本 %s\n是否更新？", "New version available: %s\nUpdate this app?", "發現新版本 %s\n是否更新？") \
    X(STORE_FEEDBACK, "反馈", "Feedback", "回饋") \
    X(STORE_FEEDBACK_TITLE, "应用反馈", "App feedback", "應用程式回饋") \
    X(STORE_FEEDBACK_HINT, "描述这个应用的问题", "Describe the problem with this app", "描述這個應用程式的問題") \
    X(STORE_FEEDBACK_SENDING, "正在提交反馈…", "Sending feedback…", "正在送出回饋…") \
    X(STORE_FEEDBACK_DONE, "反馈已提交", "Feedback sent", "回饋已送出") \
    X(STORE_FEEDBACK_EMPTY, "请先输入反馈内容", "Enter feedback first", "請先輸入回饋內容") \
    X(STORE_FEEDBACK_LIMIT, "最多300字", "Up to 300 characters", "最多300字") \
    X(STORE_DOWNLOAD_BUSY, "正在下载中，请稍后再试", "Download in progress. Please try again later.", "正在下載中，請稍後再試")

#define LANG_MANAGER_STRINGS(X) \
    X(STORE_TITLE, "应用管理", "App Manager", "應用程式管理") \
    X(STORE_NO_INSTALLED, "暂无已安装应用，请通过传输安装", "No installed apps. Use Transfer to install apps.", "尚無已安裝應用程式，請透過傳輸安裝")

#if BOARD_SUPPORTS_APP_STORE
#define LANG_ALL_STRINGS(X) LANG_STRING_LIST(X) LANG_ONLINE_STORE_STRINGS(X)
#else
#define LANG_ALL_STRINGS(X) LANG_STRING_LIST(X) LANG_MANAGER_STRINGS(X)
#endif

// X(name, zh, en, tw)
#define LANG_STRING_LIST(X) \
    X(SETTINGS_THEME_READING, "阅读主题", "Reading Theme", "閱讀主題") \
    X(READING_APPS, "我的应用", "My apps", "我的應用程式") \
    X(READING_MANAGE, "管理", "Manage", "管理") \
    X(READING_SHELF, "我的书架", "Shelf", "我的書架") \
    X(READING_TODAY, "今日阅读", "Today", "今日閱讀") \
    X(READING_TOTAL, "累计阅读", "Total", "累計閱讀") \
    X(READING_MINUTES, "分钟", "min", "分鐘") \
    X(READING_HOURS, "小时", "h", "小時") \
    X(READING_MORE, "更多", "More", "更多") \
    X(READING_EMPTY, "暂无书籍", "No books", "尚無書籍") \
    X(READING_ACTIVE, "正在阅读", "Reading", "正在閱讀") \
    X(READING_UPLOAD, "上传书籍", "Upload books", "上傳書籍") \
    X(READING_UPLOAD_HINT, "书架暂无书籍，请先上传书籍。", "Upload a book to start reading.", "書架尚無書籍，請先上傳書籍。") \
    X(READING_OPEN_SHELF, "前往书架", "Open shelf", "前往書架") \
    X(READING_SHELF_HINT, "从书架中选择一本书，开始阅读。", "Choose a book from your shelf.", "從書架中選擇一本書，開始閱讀。") \
    X(SETTINGS_STORAGE_USB_CAMERA_RESTART, "USB摄像头占用中，请重启后再使用U盘。", "USB camera is in use. Restart before using USB disk.", "USB相機佔用中，請重新啟動後再使用隨身碟。") \
    X(SETTINGS_TEST_CAMERA_USB_IRQ, "USB资源不足，请重启后重试。", "USB resources unavailable. Restart and try again.", "USB資源不足，請重新啟動後重試。") \
    X(SETTINGS_TEST_CAMERA_USB_BUSY, "USB正在使用中，请关闭占用功能或重启后重试。", "USB is in use. Close the active function or restart and try again.", "USB正在使用中，請關閉佔用功能或重新啟動後重試。") \
    X(TOUCH_MISSING_HINT, "未检测到触摸屏，请关机后检查连接。", "Touchscreen not detected. Power off and check the connection.", "未偵測到觸控螢幕，請關機後檢查連線。") \
    X(STORE_READING_INSTALLED, "正在读取已安装应用…", "Reading installed apps…", "正在讀取已安裝應用程式…") \
    X(STORE_REFRESHED, "应用列表已更新", "App list updated", "應用程式清單已更新") \
    X(STORE_CANCELLED, "已取消安装", "Installation cancelled", "已取消安裝") \
    X(STORE_REMOVING, "正在删除应用…", "Uninstalling app…", "正在刪除應用程式…") \
    X(STORE_REMOVED, "应用已删除", "App uninstalled", "應用程式已刪除") \
    X(STORE_CAT_INSTALLED, "已安装", "Installed", "已安裝") \
    X(STORE_SEARCH_HINT, "搜索应用名称", "Search app name", "搜尋應用程式名稱") \
    X(STORE_DETAILS, "应用详情", "App details", "應用程式詳情") \
    X(STORE_VERSION, "当前版本", "Version", "目前版本") \
    X(STORE_SIZE, "应用大小", "App size", "應用程式大小") \
    X(STORE_CATEGORY, "类别", "Category", "類別") \
    X(STORE_LANGUAGE, "语言", "Languages", "語言") \
    X(STORE_LANGUAGE_ZH, "简体中文", "Simplified Chinese", "簡體中文") \
    X(STORE_LANGUAGE_EN, "英语", "English", "英語") \
    X(STORE_DESCRIPTION, "应用描述", "Description", "應用程式描述") \
    X(STORE_RELEASE_NOTES, "更新说明", "Release notes", "更新說明") \
    X(STORE_PROVIDER, "提供者", "Provider", "提供者") \
    X(STORE_LAST_UPDATED, "最近更新", "Last updated", "最近更新") \
    X(STORE_NOT_PROVIDED, "未提供", "Not provided", "未提供") \
    X(STORE_LOCATION, "存储位置", "Storage", "儲存位置") \
    X(STORE_CANCEL, "取消", "Cancel", "取消") \
    X(STORE_NO_MATCH, "暂无符合条件的应用", "No matching apps", "尚無符合條件的應用程式") \
    X(STORE_CONFIRM, "确认", "Confirm", "確認") \
    X(STORE_RUN, "打开", "Open", "開啟") \
    X(STORE_REMOVE, "删除应用", "Uninstall", "刪除應用程式") \
    X(STORE_LOADING, "正在读取应用…", "Loading apps…", "正在讀取應用程式…") \
    X(STORE_BUSY, "正在处理，请稍候…", "Working. Please wait…", "正在處理，請稍候…") \
    X(STORE_CURRENT, "已是最新版本", "Already up to date", "已是最新版本") \
    X(STORE_REMOVE_CONFIRM, "确认删除此应用？安装文件和应用设置将一并删除。", "Uninstall this app? Its files and settings will be deleted.", "確認刪除此應用程式？安裝檔案和應用程式設定將一併刪除。") \
    X(STORE_SD_ERROR, "SD 卡不可用或写入失败，请检查 SD 卡及 USB 模式", "SD card unavailable or write failed. Check the card and USB mode.", "SD 卡不可用或寫入失敗，請檢查 SD 卡及 USB 模式") \
    X(STORE_FORBIDDEN, "设备未绑定或归属异常，请检查设备绑定", "Device binding unavailable. Check device binding.", "裝置未綁定或歸屬異常，請檢查裝置綁定") \
    X(STORE_UNAVAILABLE, "应用版本不可用，请刷新列表", "App version unavailable. Refresh the list.", "應用程式版本不可用，請重新整理清單") \
    X(STORE_CATALOG_EXPIRED, "应用列表已过期，请刷新", "App list expired. Refresh the list.", "應用程式清單已過期，請重新整理") \
    X(STORE_WITHDRAWN, "此版本已下架，请刷新列表", "This version was withdrawn. Refresh the list.", "此版本已下架，請重新整理清單") \
    X(STORE_PACKAGE_CHANGED, "下载信息已变化，请重新安装", "Download information changed. Install again.", "下載資訊已變化，請重新安裝") \
    X(STORE_RANGE_ERROR, "下载进度无效，请重新安装", "Download progress invalid. Install again.", "下載進度無效，請重新安裝") \
    X(STORE_UNSUPPORTED, "设备或固件不兼容，请检查固件版本", "Device or firmware incompatible. Check firmware.", "裝置或韌體不相容，請檢查韌體版本") \
    X(STORE_SERVICE_BUSY, "服务繁忙，请稍后重试", "Service busy. Try again later.", "服務繁忙，請稍後重試") \
    X(STORE_NETWORK_ERROR, "无法连接应用服务，请检查网络", "Cannot reach the app service. Check the network.", "無法連線應用程式服務，請檢查網路") \
    X(STORE_VERIFY_ERROR, "应用文件校验失败，请重新下载", "App file verification failed. Download it again.", "應用程式檔案驗證失敗，請重新下載") \
    X(STORE_MEMORY_ERROR, "可用内存不足，请关闭其他功能后重试", "Not enough memory. Close other features and try again.", "可用記憶體不足，請關閉其他功能後重試") \
    X(STORE_RUN_ERROR, "应用加载失败，请检查应用与固件的兼容性", "App could not load. Check app and firmware compatibility.", "應用程式載入失敗，請檢查應用程式與韌體的相容性") \
    X(STORE_INVALID, "应用目录无效或接口版本不兼容", "Invalid app catalog or incompatible API version.", "應用程式目錄無效或介面版本不相容") \
    X(STORE_SERVER_ERROR, "应用服务地址无效，请检查服务配置", "Invalid app service address. Check service settings.", "應用程式服務位址無效，請檢查服務設定") \
    X(DEVICE_GO_BIND, "前往绑定", "Link device", "前往綁定") \
    X(YUNXIN_BINDING_CHECKING, "正在检查设备绑定，请稍候…", "Checking device link. Please wait...", "正在檢查裝置綁定，請稍候…") \
    X(YUNXIN_BINDING_SCAN, "请使用小程序扫码绑定设备\n完成绑定后即可使用此功能", "Scan with the mini program to link your device.\nThis feature is available once linking is complete.", "請使用小程式掃描 QR Code 綁定裝置\n完成綁定後即可使用此功能") \
    X(YUNXIN_BINDING_RETRY, "暂时无法确认设备绑定，正在重试\n请保持网络连接", "Unable to confirm the device link. Retrying...\nKeep your device connected to Wi-Fi.", "暫時無法確認裝置綁定，正在重試\n請保持網路連線") \
    X(BOOK_FONT_DECREASE, "减小字号", "Smaller text", "減小字號") \
    X(BOOK_FONT_INCREASE, "增加字号", "Larger text", "增加字號") \
    X(BOOK_TURN_INTERVAL, "间隔", "Interval", "間隔") \
    X(BOOK_DEFAULT, "默认", "Default", "預設") \
    X(BOOK_DECREASE, "减小", "Decrease", "減小") \
    X(BOOK_INCREASE, "增加", "Increase", "增加") \
    X(BOOK_LETTER_GAP, "字间距", "Letter spacing", "字間距") \
    X(BOOK_INDENT, "首行缩进", "First-line indent", "首行縮排") \
    X(BOOK_AA_STRENGTH, "强度", "Strength", "強度") \
    X(BOOK_AA_LOW, "弱", "Low", "弱") \
    X(BOOK_AA_MEDIUM, "中", "Medium", "中") \
    X(BOOK_AA_HIGH, "强", "High", "強") \
    X(BOOK_FOOTER_LAYOUT, "信息布局", "Information layout", "資訊佈局") \
    X(BOOK_FOOTER_BOTTOM, "全部底部", "All at bottom", "全部底部") \
    X(BOOK_CHAPTER_LOADING, "章节内容加载中…", "Loading chapter…", "章節內容載入中…") \
    X(BOOK_FOOTER_SPLIT, "上下分栏", "Top and bottom", "上下分欄") \
    X(BOOK_INFO_PERCENT, "百分比进度", "Percentage", "百分比進度") \
    X(BOOK_INFO_PAGES, "页码", "Page number", "頁碼") \
    X(BOOK_INFO_SELECT, "选择信息", "Information", "選擇資訊") \
    X(BOOK_POSITION_SELECT, "选择位置", "Position", "選擇位置") \
    X(BOOK_POSITION_TOP_LEFT, "顶部左", "Top left", "頂部左") \
    X(BOOK_POSITION_TOP_CENTER, "顶部中", "Top center", "頂部中") \
    X(BOOK_POSITION_TOP_RIGHT, "顶部右", "Top right", "頂部右") \
    X(BOOK_POSITION_BOTTOM_LEFT, "底部左", "Bottom left", "底部左") \
    X(BOOK_POSITION_BOTTOM_CENTER, "底部中", "Bottom center", "底部中") \
    X(BOOK_POSITION_BOTTOM_RIGHT, "底部右", "Bottom right", "底部右") \
    X(BOOK_APPLY_SETTINGS, "应用设置", "Apply settings", "套用設定") \
    X(BOOK_APPLY_SUCCEEDED, "应用成功", "Applied", "套用成功") \
    X(BOOK_APPLY_FAILED, "应用失败", "Apply failed", "套用失敗") \
    X(BOOK_CUSTOM_LAYOUT, "自定义布局", "Custom layout", "自訂佈局") \
    X(BOOK_PREVIEW_BODY, "　　渭北春天树，江东日暮云。", "  Spring trees north of Wei; dusk clouds over Jiangdong.", "　　渭北春天樹，江東日暮雲。") \
    X(BOOK_UNDERLINE_POSITION, "上下位置", "Line position", "上下位置") \
    X(BOOK_INDENT_ONE, "1字", "1 char", "1字") \
    X(BOOK_INDENT_TWO, "2字", "2 chars", "2字") \
    X(BOOK_INDENT_THREE, "3字", "3 chars", "3字") \
    X(SETTINGS_TEST_FRONTLIGHT_START, "点击开启", "Tap to turn on", "點選開啟") \
    X(DEVICE_ACTIVATE_FIRST, "请先前往 CloudZao App 或小程序绑定设备", "Link your device in the CloudZao app or mini program first.", "請先前往 CloudZao App 或小程式綁定裝置") \
    X(DEVICE_LINK_APP_FIRST, "请先前往 CloudZao App 绑定设备", "Link your device in the CloudZao app first.", "請先前往 CloudZao App 綁定裝置") \
    X(XIAOZHI_ACTIVATE_FIRST, "请先前往xiaozhi.me绑定设备", "Please link your device at xiaozhi.me first", "請先前往xiaozhi.me綁定裝置") \
    X(STORAGE_IO_ERROR, "SD 卡读写异常，请检查后重试", "SD card read/write error. Check it and retry.", "SD 卡讀寫異常，請檢查後重試") \
    X(AUDIO_SERVICE_NOT_READY, "音频服务尚未就绪，请稍后重试", "Audio service is not ready. Try again shortly.", "音訊服務尚未就緒，請稍後重試") \
    X(AUDIO_CALLBACK_UNAVAILABLE, "录音回调不可用，请重新进入应用", "Recording is unavailable. Reopen the app.", "錄音回呼不可用，請重新開啟應用程式") \
    X(AUDIO_RECORDING_BUSY, "上一轮录音尚未结束，请稍后重试", "The previous recording is still finishing. Try again shortly.", "上一輪錄音尚未結束，請稍後重試") \
    X(AUDIO_MIC_BUSY, "麦克风正被其他功能使用，请结束后重试", "The microphone is in use. Stop the other recording and retry.", "麥克風正被其他功能使用，請結束後重試") \
    X(AUDIO_RECORDING_MEMORY, "录音内存不足，请稍后重试", "Not enough memory to record. Try again shortly.", "錄音記憶體不足，請稍後重試") \
    X(AUDIO_PROCESSOR_FAILED, "录音处理器初始化失败，请重新进入应用", "Recording initialization failed. Reopen the app.", "錄音處理器初始化失敗，請重新開啟應用程式") \
    X(TTF_SIZE_FAILED_FMT, "无法设置字号 %d", "Cannot set font size %d", "無法設定字號 %d") \
    X(TTF_SD_IO_FAILED, "存储卡读写失败，请检查存储卡", "SD card read/write failed. Check the card.", "儲存卡讀寫失敗，請檢查儲存卡") \
    X(TTF_NO_GLYPHS_FMT, "字号 %d 无可用字形", "No glyphs available at size %d", "字號 %d 無可用字形") \
    X(TTF_WRITE_FAILED, "字体写入失败，请检查存储卡", "Cannot write font. Check the SD card.", "字型寫入失敗，請檢查儲存卡") \
    X(TTF_VERIFY_FAILED, "字体校验失败，请重新转换", "Font verification failed. Convert again.", "字型驗證失敗，請重新轉換") \
    X(TTF_TEMPLATE_INVALID, "模板字体无效，请重新导入", "Invalid template font. Import it again.", "模板字型無效，請重新匯入") \
    X(TTF_ENGINE_INIT_FAILED, "字体引擎初始化失败", "Font engine initialization failed", "字型引擎初始化失敗") \
    X(TTF_SOURCE_OPEN_FAILED, "无法打开源字体，请检查字体文件", "Cannot open source font. Check the file.", "無法開啟源字型，請檢查字型檔案") \
    X(TTF_JOB_INVALID, "转换任务无效，请重新转换", "Invalid conversion job. Convert again.", "轉換任務無效，請重新轉換") \
    X(TTF_START_FAILED, "无法启动转换，请稍后重试", "Cannot start conversion. Try again shortly.", "無法啟動轉換，請稍後重試") \
    X(TTF_CANCELLED, "转换已取消", "Conversion cancelled", "轉換已取消") \
    X(TTF_GLYPH_MEMORY, "字形缓存内存不足，请减小字号", "Not enough memory for glyphs. Reduce the font size.", "字形快取記憶體不足，請減小字號") \
    X(TTF_CANCELLED_OR_NO_SD, "转换已取消或 SD 卡不可用", "Conversion cancelled or SD card unavailable", "轉換已取消或 SD 卡不可用") \
    X(ASSISTANT_PHOTO_FAILED, "无法拍照，请检查摄像头后重试", "Cannot capture. Check the camera and retry.", "無法拍照，請檢查相機後重試") \
    X(ASSISTANT_PHOTO_BUSY, "拍照、录音或上传正在进行，请稍后重试", "Capture, recording or upload in progress. Retry shortly.", "拍照、錄音或上傳正在進行，請稍後重試") \
    X(ASSISTANT_PHOTO_CLOSE, "请先关闭图片预览", "Close the image preview first.", "請先關閉圖片預覽") \
    X(ASSISTANT_PHOTO_UPLOADING, "正在上传图片…", "Uploading image…", "正在上傳圖片…") \
    X(ASSISTANT_PHOTO_ANALYSIS_FAILED, "图片分析失败，照片已保留，请重试", "Image analysis failed. Photo kept. Retry.", "圖片分析失敗，照片已保留，請重試") \
    X(ASSISTANT_PHOTO_DISABLED, "识图服务未开启，照片已保留", "Image service is disabled. Photo kept.", "識圖服務未開啟，照片已保留") \
    X(ASSISTANT_PHOTO_SENT, "图片提问已发送", "Image question sent.", "圖片提問已傳送") \
    X(ASSISTANT_PHOTO_QUESTION_FAILED, "提问未发送，照片已保留，请重试", "Question not sent. Photo kept. Retry.", "提問未傳送，照片已保留，請重試") \
    X(ASSISTANT_PHOTO_HISTORY_FAILED, "图片已上传，未能加入聊天记录，请重试", "Image uploaded but not added to chat. Retry.", "圖片已上傳，未能加入聊天紀錄，請重試") \
    X(ASSISTANT_PHOTO_UPLOAD_FAILED, "图片上传失败，照片已保留，请重试", "Upload failed. Photo kept. Retry.", "圖片上傳失敗，照片已保留，請重試") \
    X(ASSISTANT_RELEASE_SEND, "松开发送", "Release to send", "鬆開傳送") \
    X(ASSISTANT_SEND, "发送", "Send", "傳送") \
    X(ASSISTANT_USER_PREFIX, "用户：", "User: ", "使用者：") \
    X(ASSISTANT_CONNECTING_HOLD, "正在连接语音服务，请继续按住", "Connecting to voice service. Keep holding.", "正在連線語音服務，請繼續按住") \
    X(BOOK_IMPORT_TTF, "导入 TTF", "Import TTF", "匯入 TTF") \
    X(BOOK_ORIENT_AUTO, "自动", "Auto", "自動") \
    X(BOOK_ORIENT_TITLE, "阅读方向", "Orientation", "閱讀方向") \
    X(BOOK_WRITING_HORIZONTAL, "横排", "Horizontal", "橫排") \
    X(BOOK_WRITING_VERTICAL, "竖排", "Vertical", "直排") \
    X(BOOK_WRITING_TITLE, "文字排版", "Text layout", "文字排版") \
    X(BOOK_TEXT_ALIGN, "对齐方式", "Alignment", "對齊方式") \
    X(BOOK_TEXT_ALIGN_LEFT, "左对齐", "Left", "左對齊") \
    X(BOOK_TEXT_ALIGN_JUSTIFY, "两端对齐", "Justified", "兩端對齊") \
    X(BOOK_INLINE_IMAGES, "页内插图", "Illustrations", "頁內插圖") \
    X(BOOK_HYPHENATION, "自动断词", "Hyphenation", "自動斷字") \
    X(BOOK_ILLUSTRATION, "[插图]", "[Illustration]", "[插圖]") \
    X(BOOK_TEXT_DIRECTION, "文字方向", "Text direction", "文字方向") \
    X(BOOK_TEXT_LEFT_TO_RIGHT, "从左往右", "Left to right", "從左往右") \
    X(BOOK_TEXT_RIGHT_TO_LEFT, "从右往左", "Right to left", "從右往左") \
    X(BOOK_TURN_PUSH, "推白翻页", "Wipe", "推白翻頁") \
    X(BOOK_TURN_TITLE, "翻页设置", "Page turn settings", "翻頁設定") \
    X(BOOK_SHAKE_TURN, "晃动翻页", "Shake to turn", "晃動翻頁") \
    X(BOOK_SHAKE_LEVEL, "灵敏度", "Sensitivity", "靈敏度") \
    X(BOOK_AUTO_TURN, "定时翻页", "Auto turn", "定時翻頁") \
    X(BOOK_SPACING_TITLE, "行距设置", "Line spacing", "行距設定") \
    X(BOOK_PARA_GAP_TITLE, "段距设置", "Paragraph gap", "段距設定") \
    X(BOOK_BACKGROUND_GRID, "方格", "Grid", "方格") \
    X(BOOK_BACKGROUND_DOTS, "点阵", "Dots", "點陣") \
    X(BOOK_BACKGROUND_TITLE, "阅读背景", "Background", "閱讀背景") \
    X(BOOK_CUSTOM, "自定义", "Custom", "自訂") \
    X(BOOK_FONT_LOADING, "字体加载中…", "Loading fonts...", "字型載入中…") \
    X(BOOK_BOOKMARKS, "书签", "Bookmarks", "書籤") \
    X(BOOK_LAYOUT_WAIT, "正文正在编排，请稍后操作", "Laying out text. Try again shortly.", "正文正在編排，請稍後操作") \
    X(COMMON_MEMORY_RETRY, "内存不足，请稍后操作", "Not enough memory. Try again shortly.", "記憶體不足，請稍後操作") \
    X(BOOK_BOOKMARKS_EMPTY, "暂无书签", "No bookmarks", "尚無書籤") \
    X(BOOK_AI_ASK, "问 AI", "Ask AI", "問 AI") \
    X(BOOK_AI_ASK_PAGE, "问这页", "Ask about this page", "問這頁") \
    X(BOOK_AI_EXPLAIN, "解释", "Explain", "解釋") \
    X(BOOK_AI_TRANSLATE, "翻译", "Translate", "翻譯") \
    X(BOOK_AI_TRANSLATE_TO, "翻译成", "Translate to ", "翻譯成") \
    X(BOOK_AI_LANG_EN, "英文", "English", "英文") \
    X(BOOK_AI_LANG_ZH_TW, "繁体中文", "Traditional Chinese", "繁體中文") \
    X(BOOK_AI_LANG_JA, "日文", "Japanese", "日文") \
    X(BOOK_AI_LANG_KO, "韩文", "Korean", "韓文") \
    X(BOOK_AI_SUMMARY, "摘要", "Summarize", "摘要") \
    X(BOOK_AI_CUSTOM_QUESTION, "自订问题", "Your question", "自訂問題") \
    X(BOOK_AI_VOICE_ASK, "语音问", "Ask by voice", "語音問") \
    X(BOOK_AI_ASKING, "询问中…", "Asking...", "詢問中…") \
    X(BOOK_AI_SENDING, "正在传送内容…", "Sending text...", "正在傳送內容…") \
    X(BOOK_AI_NO_TEXT, "这页没有文字", "No text on this page", "這頁沒有文字") \
    X(BOOK_AI_OFFLINE, "无法连接，请检查网络", "Cannot connect. Check the network.", "無法連線，請檢查網路") \
    X(BOOK_AI_NOT_CONFIGURED, "尚未设定伺服器", "Server not set up", "尚未設定伺服器") \
    X(BOOK_AI_NO_ANSWER, "没有收到回答，请重试", "No answer received. Try again.", "沒有收到回答，請重試") \
    X(BOOK_AI_EMPTY_QUESTION, "请先输入问题", "Type a question first", "請先輸入問題") \
    X(BOOK_AI_SEND, "送出", "Send", "送出") \
    X(BOOK_AI_CLOSE, "关闭", "Close", "關閉") \
    X(BOOK_AI_PREV, "上一页", "Prev page", "上一頁") \
    X(BOOK_AI_NEXT, "下一页", "Next page", "下一頁") \
    X(BOOK_AI_BUSY, "正在处理，请稍候", "Busy. Try again shortly.", "正在處理，請稍候") \
    X(BOOK_SEL_EXPAND_SENTENCE, "扩到句", "Expand to sentence", "擴到句") \
    X(BOOK_SEL_EXPAND_PARA, "扩到段", "Expand to paragraph", "擴到段") \
    X(BOOK_SEL_HIGHLIGHT, "画线", "Highlight", "畫線") \
    X(BOOK_SEL_CANCEL, "取消", "Cancel", "取消") \
    X(BOOK_SEL_UNDO, "复原", "Undo", "復原") \
    X(BOOK_SEL_SAVED, "已画线", "Highlighted", "已畫線") \
    X(BOOK_SEL_SAVE_FAILED, "画线失败，请重试", "Highlight failed. Try again.", "畫線失敗，請重試") \
    X(BOOK_SEL_NO_TEXT, "此处没有文字", "No text here", "此處沒有文字") \
    X(BOOK_SEL_IMAGE_PAGE, "图文页无法选取文字", "Text can't be selected on pages with images", "圖文頁無法選取文字") \
    X(BOOK_SEL_TYPE_HIGHLIGHT, "画线", "Highlight", "畫線") \
    X(BOOK_SEL_TYPE_NOTE, "备注", "Note", "備註") \
    X(BOOK_SEL_TYPE_AI_NOTE, "AI 备注", "AI note", "AI 備註") \
    X(BOOK_SEL_ADD_NOTE, "加备注", "Add note", "加備註") \
    X(BOOK_SEL_NOTE_SAVED, "备注已保存", "Note saved", "備註已儲存") \
    X(BOOK_SEL_NOTE_DELETED, "备注已删除", "Note deleted", "備註已刪除") \
    X(BOOK_SEL_NOTE_EMPTY, "请先输入备注", "Type a note first", "請先輸入備註") \
    X(BOOK_SEL_NOTE_SAVE, "保存", "Save", "儲存") \
    X(BOOK_SEL_NOTE_DELETE, "删除", "Delete", "刪除") \
    X(BOOK_SEL_NOTE_GOTO, "前往该页", "Go to page", "前往該頁") \
    X(BOOK_SEL_NOTE_PLACEHOLDER, "输入备注", "Write a note", "輸入備註") \
    X(BOOK_SEL_ALREADY_MARKED, "已有画线，请编辑既有备注", "Already highlighted. Editing the existing note.", "已有畫線，請編輯既有備註") \
    X(BOOK_AI_SAVE_NOTE, "存成备注", "Save as note", "存成備註") \
    X(BOOK_AI_NOTE_SAVED, "已存成备注", "Saved as note", "已存成備註") \
    X(BOOK_AI_VIEW_FULL, "看全文", "View full text", "看全文") \
    X(BOOK_AI_ASK_AGAIN, "回对话追问", "Back to chat", "回對話追問") \
    X(BOOK_AI_YOUR_QUESTION, "你的问题：", "Your question: ", "你的問題：") \
    X(BOOK_AI_SELECTED_TEXT, "选取原文：", "Selected text: ", "選取原文：") \
    X(BOOK_AI_SESSION_ENDED, "对话已结束，请回书本重新提问", "Conversation ended. Go back to the book to ask again.", "對話已結束，請回書本重新提問") \
    X(BOOK_AI_SESSION_ALIVE, "对话进行中", "Conversation in progress", "對話進行中") \
    X(BOOK_AI_SESSION_ENDED_SHORT, "对话已结束", "Conversation ended", "對話已結束") \
    X(BOOK_AI_BACK_TO_BOOK_ENDED, "已回书本，对话已结束", "Back to the book. Conversation ended.", "已回書本，對話已結束") \
    X(BOOK_AI_SESSION_ALIVE_MIN_FMT, "对话进行中（约 %d 分钟后结束）", "Conversation in progress (ends in about %d min)", "對話進行中（約 %d 分鐘後結束）") \
    X(BOOK_AI_SESSION_ALIVE_SEC_FMT, "对话进行中（约 %d 秒后结束）", "Conversation in progress (ends in about %d sec)", "對話進行中（約 %d 秒後結束）") \
    X(BOOK_AI_NO_ANSWER_TEXT, "尚未收到答案文字", "No answer text yet", "尚未收到答案文字") \
    X(BOOK_SEL_UNSAVED_TITLE, "有未保存的修改", "Unsaved changes", "有未儲存的修改") \
    X(BOOK_SEL_UNSAVED_SAVE_LEAVE, "保存并离开", "Save and leave", "儲存並離開") \
    X(BOOK_SEL_UNSAVED_DISCARD, "不保存离开", "Discard and leave", "不儲存離開") \
    X(BOOK_SEL_UNSAVED_KEEP, "继续编辑", "Keep editing", "繼續編輯") \
    X(BOOK_SEL_CLEAR_NOTE_CONFIRM, "此范围已有备注，画线将清除备注，要继续吗？", "This range has a note. Highlighting will clear it. Continue?", "此範圍已有備註，畫線將清除備註，要繼續嗎？") \
    X(BOOK_SEL_CONTINUE, "继续", "Continue", "繼續") \
    X(BOOK_AI_OVERWRITE_NOTE_CONFIRM, "已有手写备注，AI 答案要如何存入？", "A handwritten note exists. How should the AI answer be saved?", "已有手寫備註，AI 答案要如何存入？") \
    X(BOOK_AI_APPEND_NOTE, "附加到备注", "Append to note", "附加到備註") \
    X(BOOK_AI_REPLACE_NOTE, "取代备注", "Replace note", "取代備註") \
    X(BOOK_AI_BACK_QUESTION, "回问题页", "Back to question", "回問題頁") \
    X(BOOK_AI_ASKING_WAIT, "询问中，请稍候", "Asking. Please wait.", "詢問中，請稍候") \
    X(BOOK_AI_RESEND, "重发上一题", "Resend question", "重送上一題") \
    X(BOOK_SEL_DELETE_CONFIRM, "删除这则画线与备注？", "Delete this highlight and note?", "刪除這則畫線與備註？") \
    X(BOOK_BOOKMARK_PAGE_FMT, "第 %u 页", "Page %u", "第 %u 頁") \
    X(BOOK_BOOKMARK_EDIT, "编辑", "Edit", "編輯") \
    X(BOOK_BOOKMARK_GO, "前往", "Go", "前往") \
    X(BOOK_BOOKMARK_SORT_NEWEST, "按添加", "Newest", "依新增") \
    X(BOOK_BOOKMARK_SORT_POSITION, "按页码", "By page", "依頁碼") \
    X(BOOK_AI_SHOW_ALL, "显示全部语言", "Show all languages", "顯示全部語言") \
    X(BOOK_AI_LAST_SUFFIX, "（上次）", " (last)", "（上次）") \
    X(BOOK_AI_SERVER_ERROR, "伺服器回应异常，请稍后再试", "Server error. Try again later.", "伺服器回應異常，請稍後再試") \
    X(BOOK_AI_PAGE_PROGRESS_FMT, "约 %d/%d 页", "Page %d of %d", "約 %d/%d 頁") \
    X(BOOK_AI_TEXT_TRUNCATED, "文字过长，只送出前段", "Text too long; only the first part was sent", "文字過長，只送出前段") \
    X(BOOK_AI_PAGE_EXPLAIN, "解释这页", "Explain this page", "解釋這頁") \
    X(BOOK_AI_PAGE_TRANSLATE, "翻译这页", "Translate this page", "翻譯這頁") \
    X(BOOK_AI_PAGE_SUMMARY, "摘要这页", "Summarize this page", "摘要這頁") \
    X(BOOK_AI_TIMEOUT, "连接超时，请再试一次", "Timed out. Please try again.", "連線逾時，請再試一次") \
    X(BOOK_AI_PAGE_FORMAT_UNSUPPORTED, "此页格式不支持问 AI，请经 Drive 转换后再问", "This page format can't be asked about. Convert via Drive first.", "此頁格式不支援問 AI，請經 Drive 轉換後再問") \
    X(BOOK_AI_PAGE_TOO_LARGE, "这页图片太大，请经 Drive 转换后再问", "This page image is too large. Convert via Drive first.", "這頁圖片太大，請經 Drive 轉換後再問") \
    X(BOOK_SEL_NOTE_TRUNCATED_SAVED, "备注过长，只存入前段", "Note too long; only the first part was saved", "備註過長，只存入前段") \
    X(BOOK_SEL_EXCERPT_TRUNCATED, "选取过长，摘录只存前段", "Selection too long; excerpt keeps only the first part", "選取過長，摘錄只存前段") \
    X(BOOK_SEL_EXCERPT_TRUNCATED_SAVED, "已保存，选取过长，摘录只存前段", "Saved. Selection too long; excerpt keeps only the first part", "已儲存，選取過長，摘錄只存前段") \
    X(BOOK_SEL_NOTE_FULL, "备注已达长度上限", "Note length limit reached", "備註已達長度上限") \
    X(BOOK_AI_CONTEXT_PAGE, "已带入本页文字", "Page text included", "已帶入本頁文字") \
    X(BOOK_AI_CONTEXT_SELECTION, "已带入选取文字", "Selected text included", "已帶入選取文字") \
    X(BOOK_AI_CONTEXT_ENDED_HINT, "对话已结束，按住说话将开始新对话", "Conversation ended. Hold to start a new one", "對話已結束，按住說話將開始新對話") \
    X(BOOK_AI_CONTEXT_RESEND_FAILED, "上下文带入失败，本次不含书中文字", "Couldn't re-attach the book text", "脈絡帶入失敗，本次不含書中文字") \
    X(BOOK_AI_VIEW_CURRENT, "看目前内容", "View so far", "看目前內容") \
    X(BOOK_AI_ANSWER_GENERATING_SUFFIX, "（答案生成中，以下为目前内容）", " (still generating; showing current text)", "（答案生成中，以下為目前內容）") \
    X(BOOK_AI_NEW_CONTENT_SUFFIX, "（有新内容，重新开启看全文可更新）", " (new content available; reopen to update)", "（有新內容，重新開啟看全文可更新）") \
    X(BOOK_DURATION_HM_FMT, "%u小时%u分钟", "%uh %um", "%u小時%u分鐘") \
    X(BOOK_READING_PROGRESS, "阅读进度", "Reading progress", "閱讀進度") \
    X(BOOK_CHAPTER_PREV, "上一章", "Prev chapter", "上一章") \
    X(BOOK_CHAPTER_NEXT, "下一章", "Next chapter", "下一章") \
    X(BOOK_PAGE_PREV, "上一页", "Previous page", "上一頁") \
    X(BOOK_PAGE_NEXT, "下一页", "Next page", "下一頁") \
    X(BOOK_PAGE_FMT, "第%d页", "Page %d", "第%d頁") \
    X(BOOK_METADATA_VOLUME_FMT, "%s 第%d卷", "%s Vol. %d", "%s 第%d卷") \
    X(BOOK_METADATA_NUMBER_FMT, "%s #%s", "%s #%s", "%s #%s") \
    X(BOOK_COMIC_SETTING_SAVED, "设置已保存，漫画暂不支持应用此项设置", "Saved. This setting does not apply to comics.", "設定已儲存，漫畫暫不支援套用此項設定") \
    X(BOOK_FONT_SELECT, "选择字体", "Choose font", "選擇字型") \
    X(BOOK_READING_SETTINGS, "阅读设置", "Reading settings", "閱讀設定") \
    X(BOOK_SELECTED_ITEMS_FMT, "已选 %u 项", "Selected %u", "已選 %u 項") \
    X(BOOK_TAP_MENU_REQUIRED, "至少保留一个菜单唤醒区域", "Keep at least one tap zone assigned to Menu.", "至少保留一個選單喚醒區域") \
    X(TTF_SOURCE, "源字体", "Source font", "源字型") \
    X(TTF_OUTPUT, "输出", "Output", "輸出") \
    X(TTF_SUCCESS, "字体转换成功，已加入字体列表", "Font converted and added to the font list.", "字型轉換成功，已加入字型清單") \
    X(TTF_CONVERTING, "转换中", "Converting", "轉換中") \
    X(TTF_FAILED, "转换失败", "Conversion failed", "轉換失敗") \
    X(TTF_EMPTY, "未找到 TTF/OTF 字体\n请放入 SD 卡 metalio/e-ink/fonts_ttf 目录", "No TTF/OTF fonts found\nPlace fonts in metalio/e-ink/fonts_ttf on the SD card", "未找到 TTF/OTF 字型\n請放入 SD 卡 metalio/e-ink/fonts_ttf 目錄") \
    X(TTF_SIZE_RANGE, "字号（20–80px）", "Font size (20–80px)", "字號（20–80px）") \
    X(TTF_OVERWRITE_HINT, "同名 .ef 文件将被覆盖。离开页面或待机将取消转换，请勿拔卡。\n直接应用会降低翻页速度。", "Existing .ef files with the same name will be replaced. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.\nApplying directly slows page turns.", "同名 .ef 檔案將被覆蓋。離開頁面或待機將取消轉換，請勿拔除 SD 卡。\n直接套用會降低翻頁速度。") \
    X(TTF_START, "开始转换", "Convert", "開始轉換") \
    X(TTF_APPLY, "直接应用", "Apply directly", "直接套用") \
    X(TTF_APPLY_FAILED, "字体加载失败，请检查字体文件或减小字号", "Cannot load font. Check the file or reduce the size.", "字型載入失敗，請檢查字型檔案或減小字號") \
    X(TTF_OUTPUT_NAME_TOO_LONG, "输出名称过长或无效，请缩短源字体文件名后重试", "Output name too long or invalid. Shorten the source filename and retry.", "輸出名稱過長或無效，請縮短源字型檔名後重試") \
    X(TTF_GENERATING, "正在生成字库", "Generating font", "正在生成字型檔") \
    X(TTF_PROGRESS_HINT, "转换完成后，字库将加入字体列表。离开页面或待机将取消转换，请勿拔卡。", "The converted font will appear in the font list. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.", "轉換完成後，字型檔將加入字型清單。離開頁面或待機將取消轉換，請勿拔卡。") \
    X(TTF_FAILED_FMT, "转换失败：%s", "Conversion failed: %s", "轉換失敗：%s") \
    X(TTF_BACK_TO_LIST, "返回导入列表", "Back to imports", "返回匯入清單") \
    X(BOOK_VIEW_COVER, "封面", "Covers", "封面") \
    X(BOOK_VIEW_LIST, "列表", "List", "清單") \
    X(BOOK_WEEK_READING, "本周阅读", "This week", "本週閱讀") \
    X(BOOK_MINUTES_FMT, "%.1f 分钟", "%.1f min", "%.1f 分鐘") \
    X(BOOK_WEEK_MON, "一", "M", "一") \
    X(BOOK_WEEK_TUE, "二", "T", "二") \
    X(BOOK_WEEK_WED, "三", "W", "三") \
    X(BOOK_WEEK_THU, "四", "T", "四") \
    X(BOOK_WEEK_FRI, "五", "F", "五") \
    X(BOOK_WEEK_SAT, "六", "S", "六") \
    X(BOOK_WEEK_SUN, "日", "S", "日") \
    X(BOOK_WEEK_DURATION, "本周阅读时长", "This week", "本週閱讀時長") \
    X(BOOK_TOTAL_DURATION, "总阅读时长", "Total reading time", "總閱讀時長") \
    X(TRANSFER_SD_CAPACITY_FAILED, "SD 卡容量读取失败", "Cannot read SD card capacity", "SD 卡容量讀取失敗") \
    X(TRANSFER_RECOVERY_FAILED, "目录读取或上传恢复失败", "Cannot read directory or recover uploads", "目錄讀取或上傳復原失敗") \
    X(TRANSFER_DIRECTORY_MISSING, "目录不存在", "Directory not found", "目錄不存在") \
    X(TRANSFER_DIRECTORY_FAILED, "目录读取失败，请检查 SD 卡后刷新", "Cannot read directory. Check the SD card and refresh.", "目錄讀取失敗，請檢查 SD 卡後重新整理") \
    X(TRANSFER_DOWNLOAD_BUSY, "上传期间暂不支持下载，请完成后重试", "Wait for the upload to finish before downloading.", "上傳期間暫不支援下載，請完成後重試") \
    X(TRANSFER_READ_FAILED, "无法读取", "Cannot read file", "無法讀取") \
    X(TRANSFER_SD_FULL, "SD 卡空间不足，原文件保留", "SD card is full. The original file is preserved.", "SD 卡空間不足，原檔案保留") \
    X(TRANSFER_MEMORY, "设备内存不足，上传已停止，原文件保留；请稍后重试", "Not enough memory. Upload stopped; the original file is preserved. Try again shortly.", "裝置記憶體不足，上傳已停止，原檔案保留；請稍後重試") \
    X(STORAGE_RESTART_REQUIRED, "内存卡状态异常，请重启设备后再试", "SD card error. Restart the device and try again.", "記憶卡狀態異常，請重新啟動裝置後再試") \
    X(TRANSFER_WRITE_FAILED, "SD 卡写入失败，原文件保留；请检查内存卡后重试", "SD card write failed. The original file is preserved. Check the card and retry.", "SD 卡寫入失敗，原檔案保留；請檢查記憶卡後重試") \
    X(TRANSFER_DISCONNECTED, "连接中断，未提交的文件已清理，原文件保留", "Disconnected. Uncommitted files were removed; the original file is preserved.", "連線中斷，未提交的檔案已清理，原檔案保留") \
    X(TRANSFER_UPLOAD_BUSY, "已有上传在进行，请稍后重试", "An upload is in progress. Try again shortly.", "已有上傳在進行，請稍後重試") \
    X(TRANSFER_INVALID_ID, "上传任务标识无效", "Invalid upload ID", "上傳任務識別碼無效") \
    X(TRANSFER_ALREADY_HANDLED, "此上传任务已处理，请刷新目录确认结果", "Upload already processed. Refresh the directory to check the result.", "此上傳任務已處理，請重新整理目錄確認結果") \
    X(TRANSFER_ENCODING_UNSUPPORTED, "不支持此上传编码，请刷新页面重试", "Unsupported upload encoding. Refresh the page and retry.", "不支援此上傳編碼，請重新整理頁面重試") \
    X(TRANSFER_INVALID_FILE, "文件名、路径或文件大小无效", "Invalid file name, path or size", "檔名、路徑或檔案大小無效") \
    X(TRANSFER_INVALID_SIZE, "文件大小无效", "Invalid file size", "檔案大小無效") \
    X(TRANSFER_SD_CAPACITY_UNAVAILABLE, "无法读取 SD 卡容量", "Cannot read SD card capacity", "無法讀取 SD 卡容量") \
    X(TRANSFER_EXISTS_CHOOSE, "已存在同名项目，请重新选择处理方式", "An item with this name already exists. Choose how to proceed.", "已存在同名項目，請重新選擇處理方式") \
    X(TRANSFER_TARGET_CHECK_FAILED, "无法检查目标文件", "Cannot check the destination file", "無法檢查目標檔案") \
    X(TRANSFER_TEMP_FAILED, "无法创建临时文件，原文件保留", "Cannot create temporary file. The original file is preserved.", "無法建立臨時檔案，原檔案保留") \
    X(TRANSFER_INCOMPLETE, "上传不完整，原文件保留", "Incomplete upload. The original file is preserved.", "上傳不完整，原檔案保留") \
    X(TRANSFER_CANCELLED, "上传已取消，原文件保留", "Upload cancelled. The original file is preserved.", "上傳已取消，原檔案保留") \
    X(TRANSFER_TARGET_CHANGED, "同名项目已变化，请重新上传", "The destination item has changed. Upload again.", "同名項目已變化，請重新上傳") \
    X(TRANSFER_TARGET_CHECK_PRESERVED, "无法检查目标文件，原文件保留", "Cannot check the destination file. The original file is preserved.", "無法檢查目標檔案，原檔案保留") \
    X(TRANSFER_BACKUP_FAILED, "无法保护原文件，已取消覆盖", "Cannot back up the original file. Replacement cancelled.", "無法保護原檔案，已取消覆蓋") \
    X(TRANSFER_COMMIT_FAILED, "提交失败，原文件保留", "Save failed. The original file is preserved.", "提交失敗，原檔案保留") \
    X(TRANSFER_RESTORE_FAILED, "提交失败，原文件备份已保留，恢复 SD 卡后刷新目录重试", "Save failed. The original backup is preserved. Restore the SD card, refresh and retry.", "提交失敗，原檔案備份已保留，復原 SD 卡後重新整理目錄重試") \
    X(TRANSFER_INVALID_STREAM, "压缩流或数据长度错误，原文件保留", "Invalid compressed data or length. The original file is preserved.", "壓縮流或資料長度錯誤，原檔案保留") \
    X(TRANSFER_UPLOAD_MISSING, "未找到此连接的上传任务", "No upload found for this connection", "未找到此連線的上傳任務") \
    X(TRANSFER_INVALID_COMMAND, "上传命令无效", "Invalid upload command", "上傳指令無效") \
    X(TRANSFER_PATH_BUSY, "此路径正在上传，请完成后重试", "An upload is using this path. Wait for it to finish.", "此路徑正在上傳，請完成後重試") \
    X(TRANSFER_CREATE_FAILED, "创建失败", "Creation failed", "建立失敗") \
    X(TRANSFER_DELETE_ROOT_INVALID, "路径无效或不允许删除根目录", "Invalid path or root directory deletion is not allowed", "路徑無效或不允許刪除根目錄") \
    X(TRANSFER_DIRECTORY_BUSY, "此路径包含正在上传的文件，请完成后重试", "This directory contains an active upload. Wait for it to finish.", "此路徑包含正在上傳的檔案，請完成後重試") \
    X(TRANSFER_DELETE_PARTIAL, "部分项目未删除，可能是文件使用中、路径过长或 SD 卡异常；已删除内容无法恢复，请刷新确认", "Some items could not be deleted. Files may be in use, paths too long, or the SD card faulty. Deleted items cannot be restored. Refresh to check.", "部分項目未刪除，可能是檔案使用中、路徑過長或 SD 卡異常；已刪除內容無法復原，請重新整理確認") \
    X(TRANSFER_PATH_UNAVAILABLE, "路径过长或目录暂不可用", "Path is too long or directory is unavailable", "路徑過長或目錄暫不可用") \
    X(TRANSFER_EXISTS, "已存在同名项目", "An item with this name already exists", "已存在同名項目") \
    X(TRANSFER_ITEM_CHECK_FAILED, "无法检查目标项目", "Cannot check the destination item", "無法檢查目標項目") \
    X(TRANSFER_RENAME_FAILED, "改名失败", "Rename failed", "改名失敗") \
    X(TRANSFER_MOVE_SELF, "不能移动到自身或子目录", "Cannot move into itself or a subdirectory", "不能移動到自身或子目錄") \
    X(TRANSFER_DEST_UNAVAILABLE, "路径过长或目标目录暂不可用", "Path is too long or destination is unavailable", "路徑過長或目標目錄暫不可用") \
    X(TRANSFER_DEST_EXISTS, "目标已存在同名项目", "An item with this name already exists at the destination", "目標已存在同名項目") \
    X(TRANSFER_MOVE_FAILED, "移动失败", "Move failed", "移動失敗") \
    X(TRANSFER_HOTSPOT_STOPPING, "热点正在关闭", "Hotspot is shutting down", "熱點正在關閉") \
    X(TRANSFER_REQUEST_BUSY, "文件请求繁忙，请稍后重试", "File service is busy. Try again shortly.", "檔案請求繁忙，請稍後重試") \
    X(CLOUD_WIFI_PREPARING, "正在准备WIFI传输…", "Preparing Wi-Fi transfer...", "正在準備WIFI傳輸…") \
    X(CLOUD_TAB_WIFI, "WIFI传输", "Wi-Fi", "WIFI傳輸") \
    X(COMMON_RESTART, "重启", "Restart", "重新啟動") \
    X(NETWORK_SCANNING_SHORT, "正在扫描", "Scanning", "正在掃描") \
    X(NETWORK_SAVED_COUNT_FMT, "已保存（%d）", "Saved (%d)", "已儲存（%d）") \
    X(NETWORK_UNSAVED_COUNT_FMT, "未保存（%d）", "Unsaved (%d)", "未儲存（%d）") \
    X(NETWORK_NO_SAVED_NEARBY, "附近暂无已保存网络", "No saved networks nearby", "附近尚無已儲存網路") \
    X(NETWORK_NO_UNSAVED_NEARBY, "附近暂无未保存网络", "No unsaved networks nearby", "附近尚無未儲存網路") \
    X(NETWORK_TRANSFER_READY, "WIFI传输已就绪", "Wi-Fi transfer is ready", "WIFI傳輸已就緒") \
    X(NETWORK_TRANSFER_OPEN_HINT, "手机或电脑连接同一WIFI\n扫码或用浏览器打开下方网址", "Connect your phone or computer to the same Wi-Fi network.\nScan the code or open the address below in a browser.", "手機或電腦連線同一WIFI\n掃描 QR Code 或用瀏覽器開啟下方網址") \
    X(NETWORK_TRANSFER_STOP_HINT, "切换传输方式或退出传输页将停止传输", "Switching transfer mode or leaving this page stops the transfer.", "切換傳輸方式或退出傳輸頁將停止傳輸") \
    X(NETWORK_BACK_TO_LIST, "返回列表", "Back to list", "返回清單") \
    X(NETWORK_CURRENT_SSID_FMT, "当前网络：%s", "Network: %s", "目前網路：%s") \
    X(QUICK_ENABLED, "已开启", "On", "已開啟") \
    X(QUICK_DISABLED, "已关闭", "Off", "已關閉") \
    X(QUICK_SWITCHING, "切换中", "Switching", "切換中") \
    X(QUICK_FAILED, "请重试", "Retry", "請重試") \
    X(QUICK_CONNECTED, "已连接", "Connected", "已連線") \
    X(QUICK_CONNECTING, "连接中", "Connecting", "連線中") \
    X(QUICK_DISCONNECTED, "未连接", "Offline", "未連線") \
    X(SETTINGS_DISPLAY_GRAY_HINT, "清屏后显示 16 阶原生灰度；00 为黑，15 为白。", "After clearing, 16 native gray levels are displayed: 00 is black; 15 is white.", "清除畫面後顯示 16 階原生灰階；00 為黑，15 為白。") \
    X(SETTINGS_DISPLAY_BUSY, "屏幕忙，请稍后重试。", "Display is busy. Try again shortly.", "螢幕忙，請稍後重試。") \
    X(SETTINGS_TEST_DISPLAY, "显示测试", "Display test", "顯示測試") \
    X(SETTINGS_DISPLAY_START_HINT, "点击“16 阶灰阶”开始测试。\n下方应显示从黑到白的 16 条灰阶，编号 00–15。", "Tap 16 gray levels to start.\n16 bars from black to white should appear below, numbered 00–15.", "點選「16 階灰階」開始測試。\n下方應顯示從黑到白的 16 條灰階，編號 00–15。") \
    X(SETTINGS_DISPLAY_GRAY, "16 阶灰阶", "16 gray levels", "16 階灰階") \
    X(SETTINGS_DISPLAY_DITHER, "点阵灰阶对照", "Dither comparison", "點陣灰階對照") \
    X(SETTINGS_DISPLAY_DITHER_HINT, "黑白点阵对照：用黑白像素模拟灰度。", "Dither comparison: black and white pixels simulate gray levels.", "黑白點陣對照：用黑白畫素模擬灰階。") \
    X(SETTINGS_DISPLAY_RETEST_HINT, "可重复点击测试；NEXT 重测，PREV 返回。", "Tap to repeat. NEXT retests; PREV goes back.", "可重複點選測試；NEXT 重測，PREV 返回。") \
    X(WB_STATUS_QUERYING, "（状态查询中）", "(Checking)", "（狀態查詢中）") \
    X(WB_STATUS_FAILED, "（查询失败）", "(Check failed)", "（查詢失敗）") \
    X(WB_STATUS_ONLINE, "（在线）", "(Online)", "（線上）") \
    X(WB_STATUS_OFFLINE, "（离线）", "(Offline)", "（離線）") \
    X(WB_STATUS_UNKNOWN, "（未知）", "(Unknown)", "（未知）") \
    X(WB_AUTH_CHECKING, "正在检查 WorkBuddy 授权…", "Checking WorkBuddy authorization...", "正在檢查 WorkBuddy 授權…") \
    X(WB_SYNC_MESSAGES, "同步消息", "Sync messages", "同步訊息") \
    X(WB_REFRESHING, "刷新中", "Refreshing", "重新整理中") \
    X(WB_AUTH_SAVED_CHECKING, "设备授权已保存，正在确认电脑连接…", "Authorization saved. Checking the computer connection...", "裝置授權已儲存，正在確認電腦連線…") \
    X(WB_CONNECTED, "电脑已连接，可以开始使用。", "Computer connected. Ready to use.", "電腦已連線，可以開始使用。") \
    X(WB_BOUND_OFFLINE, "设备已绑定，电脑暂未连接。\n请在电脑打开对应账号的 WorkBuddy，连接后从菜单“同步消息”重试。", "Device linked; computer is offline.\nOpen WorkBuddy on your computer with the linked account, then choose Sync messages from the menu.", "裝置已綁定，電腦暫未連線。\n請在電腦開啟對應帳號的 WorkBuddy，連線後從選單「同步訊息」重試。") \
    X(WB_BOUND_CONNECT_FAILED, "设备已绑定，暂时无法连接电脑：\n", "Device linked. Cannot connect to the computer:\n", "裝置已綁定，暫時無法連線電腦：\n") \
    X(WB_RELINK_HINT, "\n\n处理提示中的问题后，再点击右上角菜单“重新绑定”。", "\n\nResolve the issue, then choose Relink from the top-right menu.", "\n\n處理提示中的問題後，再點選右上角選單「重新綁定」。") \
    X(WB_SYNC_RETRY_HINT, "\n\n无需重复扫码，可从菜单“同步消息”重试。", "\n\nChoose Sync messages from the menu to retry. No need to scan again.", "\n\n無需重複掃描 QR Code，可從選單「同步訊息」重試。") \
    X(WB_QR_GENERATING, "正在生成新的授权二维码…", "Generating a new authorization code...", "正在生成新的授權 QR Code…") \
    X(WB_SCAN_FRIEND, "请朋友扫码，用自己的账号完成授权", "Ask your friend to scan and authorize with their own account.", "請朋友掃描 QR Code，用自己的帳號完成授權") \
    X(WB_SCAN_AUTHORIZE, "请用手机扫码登录并授权", "Scan with your phone to sign in and authorize.", "請用手機掃描 QR Code 登入並授權") \
    X(WB_AUTH_INCOMPLETE, "授权未完成，请刷新二维码重试", "Authorization incomplete. Refresh the code and retry.", "授權未完成，請重新整理 QR Code 重試") \
    X(WB_QR_EXPIRED, "二维码已过期，请点击刷新", "Code expired. Tap Refresh.", "QR Code 已過期，請點選重新整理") \
    X(WB_AUTH_RECONNECTING, "网络暂时中断，正在重新查询授权…", "Connection interrupted. Checking authorization again...", "網路暫時中斷，正在重新查詢授權…") \
    X(WB_AUTHORIZE_PHONE, "请在手机上完成腾讯 WorkBuddy 授权", "Complete Tencent WorkBuddy authorization on your phone.", "請在手機上完成騰訊 WorkBuddy 授權") \
    X(WB_WAIT_CLOSE, "正在等待上一次连接关闭…", "Waiting for the previous connection to close...", "正在等待上一次連線關閉…") \
    X(WB_WAIT_MEMORY, "内存不足，正在等待资源释放…", "Not enough memory. Waiting for resources...", "記憶體不足，正在等待資源釋放…") \
    X(WB_RELINK_PREPARING, "正在准备重新绑定…", "Preparing to relink...", "正在準備重新綁定…") \
    X(WB_LINK_CHECKING, "正在检查绑定，请稍候…", "Checking device link. Please wait...", "正在檢查綁定，請稍候…") \
    X(WB_REPLY_INTERRUPTED, "助理指令已受理，但自动读取中断：\n", "Request accepted, but reply retrieval was interrupted:\n", "助理指令已受理，但自動讀取中斷：\n") \
    X(WB_TASK_CONTINUES_HINT, "\n\n助理任务可能继续执行。可从菜单“同步消息”查看，请勿重复发送同一指令。", "\n\nThe task may still be running. Choose Sync messages to check. Avoid sending the same request again.", "\n\n助理任務可能繼續執行。可從選單「同步訊息」檢視，請勿重複傳送同一指令。") \
    X(WB_REPLY_TIMEOUT, "助理指令已受理，三分钟内暂未读到回复。助理任务仍可能继续执行，稍后可从菜单“同步消息”查看，请勿重复发送同一指令。", "Request accepted, but no reply received within three minutes. The task may still be running. Choose Sync messages later to check. Avoid sending the same request again.", "助理指令已受理，三分鐘內暫未讀到回覆。助理任務仍可能繼續執行，稍後可從選單「同步訊息」檢視，請勿重複傳送同一指令。") \
    X(WB_RECORDING_CANCELLED, "录音已取消", "Recording cancelled", "錄音已取消") \
    X(AUDIO_MODULE_INIT_FAILED, "音频模块初始化失败，请检查模块连接后重启设备", "Audio module initialization failed. Check the connection and restart the device.", "音訊模組初始化失敗，請檢查模組連線後重新啟動裝置") \
    X(AUDIO_MODULE_NOT_READY, "音频模块尚未就绪，请稍后重试", "Audio module is not ready. Try again shortly.", "音訊模組尚未就緒，請稍後重試") \
    X(WB_RECORDING_TASK_BUSY, "录音任务暂忙，请稍后重试", "Recording is busy. Try again shortly.", "錄音任務暫忙，請稍後重試") \
    X(WB_SEND_UNCONFIRMED_HINT, "\n\n发送结果尚未确认，请先查看助理消息，避免重复发送同一指令。", "\n\nDelivery is unconfirmed. Check assistant messages before sending the request again.", "\n\n傳送結果尚未確認，請先檢視助理訊息，避免重複傳送同一指令。") \
    X(WB_RECOGNITION_INCOMPLETE_HINT, "\n\n本次识别未完成，指令未发送到电脑。", "\n\nRecognition did not finish. The request was not sent to the computer.", "\n\n本次識別未完成，指令未傳送到電腦。") \
    X(WB_PREVIOUS_CLOSING, "上一轮连接正在关闭，请稍后再试", "The previous connection is closing. Try again shortly.", "上一輪連線正在關閉，請稍後再試") \
    X(WB_CONTEXT_MEMORY, "请求上下文内存不足，请稍后再试", "Not enough memory for the request. Try again shortly.", "請求上下文記憶體不足，請稍後再試") \
    X(WB_TASK_MEMORY, "语音或消息任务内存不足，请稍后再试", "Not enough memory for voice or messages. Try again shortly.", "語音或訊息任務記憶體不足，請稍後再試") \
    X(WB_HOLD_TO_SPEAK_HINT, "请持续按住，看到倾听波形后再说话（至少半秒）", "Keep holding. Speak after the listening waveform appears (at least half a second).", "請持續按住，看到傾聽波形後再說話（至少半秒）") \
    X(WB_RECORDING_FINISH_BUSY, "录音收尾任务暂忙，请稍后重试", "Recording is finishing. Try again shortly.", "錄音收尾任務暫忙，請稍後重試") \
    X(WB_MINUTE_SUFFIX, " 分钟", " min", " 分鐘") \
    X(WB_SECOND_SUFFIX, " 秒", " sec", " 秒") \
    X(WB_CONFIRM_PHONE, "请在手机上确认绑定", "Confirm the device link on your phone.", "請在手機上確認綁定") \
    X(WB_QR_VALIDITY_PREFIX, "手机扫码绑定助理\n二维码有效期 ", "Scan with your phone to link the assistant\nCode valid for ", "手機掃描 QR Code 綁定助理\nQR Code 有效期 ") \
    X(WB_QR_FAILED, "二维码生成失败，请点击刷新重试。", "Cannot generate code. Tap Refresh to retry.", "QR Code 生成失敗，請點選重新整理重試。") \
    X(COMMON_QR_DISPLAY_FAILED, "二维码暂时无法显示", "Cannot display the code", "QR Code 暫時無法顯示") \
    X(WB_RELINK_WAIT, "正在准备重新绑定，请稍候…", "Preparing to relink. Please wait...", "正在準備重新綁定，請稍候…") \
    X(WB_RECOGNIZING, "正在识别…", "Recognizing...", "正在識別…") \
    X(WB_SYNCING, "正在同步消息…", "Syncing messages...", "正在同步訊息…") \
    X(WB_SENDING, "正在发送…", "Sending...", "正在傳送…") \
    X(WB_PROCESSING, "助理正在处理…", "Assistant is working...", "助理正在處理…") \
    X(WB_NO_MESSAGES, "暂无可同步的文本消息", "No text messages to sync", "尚無可同步的文字訊息") \
    X(WB_SYNCED, "消息已同步", "Messages synced", "訊息已同步") \
    X(WB_LAYOUT_FAILED, "消息排版失败，请稍后重试", "Cannot lay out messages. Try again shortly.", "訊息排版失敗，請稍後重試") \
    X(WB_RELINK, "重新绑定", "Relink", "重新綁定") \
    X(WB_RELINK_TITLE, "重新绑定助理账号？", "Relink the assistant account?", "重新綁定助理帳號？") \
    X(WB_RELINK_WARNING, "新账号授权成功前，保留原绑定。已提交的任务可能继续执行。", "The current link is kept until the new account is authorized. Submitted tasks may continue running.", "新帳號授權成功前，保留原綁定。已提交的任務可能繼續執行。") \
    X(WB_RELINK_CANCEL, "暂不更换", "Keep current", "暫不更換") \
    X(WB_RELINK_CONTINUE, "继续绑定", "Continue", "繼續綁定") \
    X(WB_SCAN_LINK, "请使用手机扫码绑定", "Scan with your phone to link the device.", "請使用手機掃描 QR Code 綁定") \
    X(WB_STOPPED_HINT, "本次录音或等待已停止。已提交的任务可能继续执行，可同步消息查看。", "Recording or waiting stopped. Submitted tasks may continue running. Sync messages to check.", "本次錄音或等待已停止。已提交的任務可能繼續執行，可同步訊息檢視。") \
    X(WB_STOPPED, "已停止录音或等待，可继续对话", "Recording or waiting stopped. You can continue chatting.", "已停止錄音或等待，可繼續對話") \
    X(WB_WELCOME_READY, "已经准备好了，随时可以开始对话。", "Ready whenever you are. Start a conversation.", "已經準備好了，隨時可以開始對話。") \
    X(WB_WELCOME_TASK, "今天想处理些什么？我来帮你一起完成。", "What would you like to work on today?", "今天想處理些什麼？我來幫你一起完成。") \
    X(WB_WELCOME_IDEAS, "有什么想法或安排，都可以说给我听。", "Tell me about your ideas or plans.", "有什麼想法或安排，都可以說給我聽。") \
    X(WB_HISTORY_MEMORY, "历史内存不足，请稍后重试", "Not enough memory for chat history. Try again shortly.", "歷史記憶體不足，請稍後重試") \
    X(WB_ME_PREFIX, "我：", "Me: ", "我：") \
    X(WB_ASSISTANT_PREFIX, "助理：", "Assistant: ", "助理：") \
    X(AUDIO_SERVICE_START_FAILED, "音频服务启动失败，请稍后重试", "Audio service failed to start. Try again shortly.", "音訊服務啟動失敗，請稍後重試") \
    X(WB_STORAGE_TASK_BUSY, "设备存储任务暂忙，请稍后重试", "Device storage task is busy. Try again shortly.", "裝置儲存任務暫忙，請稍後重試") \
    X(WB_STORAGE_BUSY, "设备存储暂忙，请稍后重试", "Device storage is busy. Try again shortly.", "裝置儲存暫忙，請稍後重試") \
    X(WB_ENDPOINT_MISSING, "尚未配置 WorkBuddy 服务地址", "WorkBuddy service address is not configured.", "尚未設定 WorkBuddy 服務位址") \
    X(WB_NETWORK_SETTINGS_HINT, "网络未连接，请先在设置中连接网络", "No network. Connect in Settings first.", "網路未連線，請先在設定中連線網路") \
    X(WB_CONNECTION_CREATE_FAILED, "无法创建网络连接，请稍后再试", "Cannot create a network connection. Try again shortly.", "無法建立網路連線，請稍後再試") \
    X(WB_SERVICE_TIMEOUT, "服务连接失败或请求超时，请稍后重试", "Service connection failed or request timed out. Try again shortly.", "服務連線失敗或請求逾時，請稍後重試") \
    X(WB_RESPONSE_TIMEOUT, "等待服务响应超时，请稍后重试", "Service response timed out. Try again shortly.", "等待服務回應逾時，請稍後重試") \
    X(WB_RESPONSE_READ_FAILED, "服务响应读取失败，请稍后重试", "Cannot read service response. Try again shortly.", "服務回應讀取失敗，請稍後重試") \
    X(WB_RESPONSE_TOO_LONG, "服务响应过长，请稍后重试", "Service response is too long. Try again shortly.", "服務回應過長，請稍後重試") \
    X(WB_HTTP_ERROR_PREFIX, "服务暂时不可用（HTTP ", "Service unavailable (HTTP ", "服務暫時不可用（HTTP ") \
    X(WB_RESPONSE_INVALID, "服务返回异常，请稍后重试", "Invalid service response. Try again shortly.", "服務返回異常，請稍後重試") \
    X(WB_NO_REPLY, "服务没有返回回复，请稍后重试", "No reply from the service. Try again shortly.", "服務沒有返回回覆，請稍後重試") \
    X(WB_VOICE_ENDPOINT_MISSING, "尚未配置实时语音服务地址", "Live voice service address is not configured.", "尚未設定即時語音服務位址") \
    X(WB_TOKEN_MISSING_SCAN, "设备授权凭证缺失，请重新扫码授权", "Authorization credentials are missing. Scan again to authorize.", "裝置授權憑證缺失，請重新掃描 QR Code 授權") \
    X(WB_VOICE_ENDPOINT_INVALID, "实时语音服务地址格式无效", "Invalid live voice service address", "即時語音服務位址格式無效") \
    X(WB_RECORDING_BUFFER_MEMORY, "录音缓存内存不足，请稍后再试", "Not enough recording buffer memory. Try again shortly.", "錄音快取記憶體不足，請稍後再試") \
    X(WB_TOKEN_NOT_SAVED, "设备尚未保存授权凭证", "No authorization credentials saved on the device", "裝置尚未儲存授權憑證") \
    X(WB_ONLINE_STATUS_INVALID, "服务没有返回有效的电脑在线状态", "Service returned no valid computer connection status.", "服務沒有返回有效的電腦線上狀態") \
    X(WB_AUTH_STATUS_MISSING, "服务未返回设备授权状态", "Service returned no device authorization status.", "服務未返回裝置授權狀態") \
    X(WB_SCAN_CANCELLED, "扫码请求已取消", "Scan request cancelled", "掃描 QR Code 請求已取消") \
    X(WB_RELINK_UNSUPPORTED, "服务暂不支持重新绑定，请联系管理员更新服务", "Relinking is unavailable. Ask the administrator to update the service.", "服務暫不支援重新綁定，請聯絡管理員更新服務") \
    X(WB_QR_RESPONSE_INVALID, "服务返回的扫码信息无效", "Service returned invalid scan information.", "服務返回的掃描 QR Code 資訊無效") \
    X(WB_AUTH_SAVE_FAILED, "无法保存设备授权，请释放存储空间后重试", "Cannot save device authorization. Free storage space and retry.", "無法儲存裝置授權，請釋放儲存空間後重試") \
    X(WB_SCAN_SESSION_INVALID, "扫码会话无效，请刷新二维码", "Invalid scan session. Refresh the code.", "掃描 QR Code 會話無效，請重新整理 QR Code") \
    X(WB_AUTH_STATUS_INVALID, "服务返回的授权状态无效，请刷新二维码", "Invalid authorization status. Refresh the code.", "服務返回的授權狀態無效，請重新整理 QR Code") \
    X(WB_TOKEN_SAVE_FAILED, "授权成功但设备凭证保存失败，请重新进入应用重试", "Authorized, but credentials could not be saved. Reopen the app and retry.", "授權成功但裝置憑證儲存失敗，請重新開啟應用程式重試") \
    X(WB_ENTER_QUESTION, "请先输入问题", "Enter a question first.", "請先輸入問題") \
    X(WB_QUESTION_INVALID, "问题过长或包含无效字符，请缩短后重试", "Question is too long or contains invalid characters. Shorten it and retry.", "問題過長或包含無效字元，請縮短後重試") \
    X(WB_AUTHORIZE_FIRST, "请先扫码登录并授权 WorkBuddy", "Scan to sign in and authorize WorkBuddy first.", "請先掃描 QR Code 登入並授權 WorkBuddy") \
    X(WB_TEXT_MEMORY, "内存不足，暂时无法发送文字", "Not enough memory to send text.", "記憶體不足，暫時無法傳送文字") \
    X(WB_MESSAGE_INVALID, "消息格式不正确，请更新服务后重试", "Invalid message format. Update the service and retry.", "訊息格式不正確，請更新服務後重試") \
    X(WB_REQUEST_ID_INVALID, "电脑受理编号无效，无法自动读取回复", "Invalid computer request ID. Cannot retrieve replies automatically.", "電腦受理編號無效，無法自動讀取回覆") \
    X(WB_TOKEN_MISSING, "设备授权凭证缺失，请重新授权", "Authorization credentials are missing. Authorize again.", "裝置授權憑證缺失，請重新授權") \
    X(WB_AUTO_REPLY_UNAVAILABLE, "自动回复接口尚不可用，请先更新Java服务；可点电脑消息手动查看", "Automatic replies are unavailable. Update the Java service, or sync messages manually.", "自動回覆介面尚不可用，請先更新Java服務；可點電腦訊息手動檢視") \
    X(WB_AUTO_REPLY_MISMATCH, "自动回复数据与本次受理编号不匹配，请稍后手动查看电脑消息", "Reply does not match this request. Sync messages manually later.", "自動回覆資料與本次受理編號不相符，請稍後手動檢視電腦訊息") \
    X(WB_VOICE_RESPONSE_FORMAT, "实时语音响应格式异常", "Invalid live voice response format", "即時語音回應格式異常") \
    X(WB_VOICE_RESPONSE_INVALID, "实时语音响应无效", "Invalid live voice response", "即時語音回應無效") \
    X(WB_VOICE_SESSION_MISMATCH, "实时语音会话编号不匹配", "Live voice session ID mismatch", "即時語音會話編號不相符") \
    X(WB_VOICE_RECOGNITION_FAILED, "实时语音识别失败，请重新说话", "Live voice recognition failed. Speak again.", "即時語音識別失敗，請重新說話") \
    X(WB_VOICE_TEXT_INVALID, "实时识别文字为空、过长或顺序错误", "Recognized text is empty, too long or out of order.", "即時識別文字為空、過長或順序錯誤") \
    X(WB_VOICE_VERSION, "实时语音协议版本不兼容，请更新Java服务", "Incompatible live voice protocol. Update the Java service.", "即時語音協定版本不相容，請更新Java服務") \
    X(WB_VOICE_BUFFER_FAILED, "实时录音缓冲申请失败", "Cannot allocate live recording buffer", "即時錄音緩衝申請失敗") \
    X(WB_VOICE_NETWORK_HINT, "网络未连接，请重新连接后说话", "No network. Reconnect before speaking.", "網路未連線，請重新連線後說話") \
    X(WB_VOICE_CONNECTION_CREATE, "无法创建实时语音连接", "Cannot create live voice connection", "無法建立即時語音連線") \
    X(WB_VOICE_TRANSFER_FAILED, "实时语音传输异常，请重新说话", "Live voice transfer failed. Speak again.", "即時語音傳輸異常，請重新說話") \
    X(WB_VOICE_CONNECTION_FAILED, "实时语音连接失败，请检查Java版本、WebSocket代理和设备授权", "Live voice connection failed. Check the Java service version, WebSocket proxy and device authorization.", "即時語音連線失敗，請檢查Java版本、WebSocket代理和裝置授權") \
    X(WB_VOICE_EARLY_END, "识别提前结束，指令未发送", "Recognition ended early. Request not sent.", "識別提前結束，指令未傳送") \
    X(WB_VOICE_DISCONNECTED, "语音连接中断，指令未发送，请重新说话", "Voice disconnected. Request not sent. Speak again.", "語音連線中斷，指令未傳送，請重新說話") \
    X(WB_VOICE_READY_TIMEOUT, "等待语音服务就绪超时，请稍后重试", "Voice service did not become ready in time. Try again shortly.", "等待語音服務就緒逾時，請稍後重試") \
    X(WB_VOICE_FINAL_TIMEOUT, "等待最终识别结果超时，请重新说话", "Final recognition result timed out. Speak again.", "等待最終識別結果逾時，請重新說話") \
    X(WB_VOICE_OVERFLOW, "实时音频待发送缓冲已满，请检查网络后重试", "Pending audio buffer is full. Check the network and retry.", "即時音訊待傳送緩衝已滿，請檢查網路後重試") \
    X(WB_VOICE_BUFFER_UNAVAILABLE, "实时录音缓冲不可用，请重新进入应用", "Live recording buffer is unavailable. Reopen the app.", "即時錄音緩衝不可用，請重新開啟應用程式") \
    X(WB_VOICE_PACKET_INVALID, "录音数据无效，请重新进入应用", "Recording data is invalid. Reopen the app.", "錄音資料無效，請重新開啟應用程式") \
    X(WB_VOICE_SEND_FAILED, "实时音频发送失败，请重新说话", "Live audio send failed. Speak again.", "即時音訊傳送失敗，請重新說話") \
    X(WB_AUDIO_CAPTURE_FAILED, "语音采集或编码失败，请重新说话", "Audio capture or encoding failed. Speak again.", "語音擷取或編碼失敗，請重新說話") \
    X(WB_VOICE_TOO_SHORT, "录音不足半秒，请按住并说话更久", "Recording is shorter than half a second. Hold and speak longer.", "錄音不足半秒，請按住並說話更久") \
    X(WB_VOICE_INCOMPLETE, "录音发送字节数不匹配，请重新说话", "Sent audio byte count does not match the recording. Speak again.", "錄音傳送位元組數不相符，請重新說話") \
    X(WB_VOICE_FINISH_FAILED, "语音结束确认发送失败", "Cannot send end-of-voice confirmation", "語音結束確認傳送失敗") \
    X(WB_VOICE_CANCELLED, "本次语音已取消，指令未发送", "Voice cancelled. Request not sent.", "本次語音已取消，指令未傳送") \
    X(BOOK_BOOKMARK_LAYOUT_BUSY, "正文正在编排，请稍后添加书签", "Laying out text. Add the bookmark shortly.", "正文正在編排，請稍後新增書籤") \
    X(BOOK_BOOKMARK_ADD_MEMORY, "内存不足，无法添加书签", "Not enough memory to add a bookmark", "記憶體不足，無法新增書籤") \
    X(BOOK_BOOKMARK_LOCATE_FAILED, "无法定位书签，请检查书籍是否发生变化", "Cannot locate bookmark. Check whether the book has changed.", "無法定位書籤，請檢查書籍是否發生變化") \
    X(ASSISTANT_AI_PREFIX, "AI：", "AI: ", "AI：") \
    X(BOOK_BOOKMARK_IMAGE_SUFFIX, "（图片或章节页）", " (Image or chapter page)", "（圖片或章節頁）") \
    X(BOOK_BOOKMARK_IMAGE, "图片或章节页", "Image or chapter page", "圖片或章節頁") \
    X(WIFI_DISABLED_RETRY, "Wi-Fi 已关闭，请打开 Wi-Fi 后重试", "Wi-Fi is off. Turn it on and try again.", "Wi-Fi 已關閉，請開啟 Wi-Fi 後重試") \
    X(AUDIO_INIT_FAILED, "音频初始化失败", "Audio initialization failed", "音訊初始化失敗") \
    X(SETTINGS_TEST_CAMERA_DETECTED, "已检测到", "Detected", "已偵測到") \
    X(SETTINGS_TEST_CAMERA_NOT_DETECTED, "未检测到", "Not detected", "未偵測到") \
    X(SETTINGS_TEST_CAMERA_SHOT, "拍照", "Capture", "拍照") \
    X(SETTINGS_TEST_CAMERA_RESULT, "拍照结果", "Camera result", "拍照結果") \
    X(SETTINGS_TEST_CAPTURING, "拍照中…", "Capturing…", "拍照中…") \
    X(SETTINGS_TEST_DETECTING, "检测中…", "Detecting…", "偵測中…") \
    X(SETTINGS_TEST_TASK_CREATE_FAIL, "任务创建失败", "Task creation failed", "任務建立失敗") \
    X(SETTINGS_TEST_CELL_EXT, "4G·外置", "4G·External", "4G·外接") \
    X(SETTINGS_TEST_CELL_INT, "4G·内置", "4G·Internal", "4G·內建") \
    X(SETTINGS_TEST_SCANNING, "扫描中…", "Scanning…", "掃描中…") \
    X(SETTINGS_TEST_WIFI_CLOSE, "关闭", "Close", "關閉") \
    X(SETTINGS_TEST_WIFI_RECONNECT, "重连", "Reconnect", "重新連線") \
    X(REGISTERING_NETWORK, "等待网络...", "Waiting for network...", "等待網路...") \
    X(SETTINGS_NET_NOT_4G, "当前不在 4G 模式，无法切换", "Not in 4G mode, cannot switch", "目前不在 4G 模式，無法切換") \
    X(SETTINGS_NET_NO_4G, "未检测到 4G 模块", "No 4G module", "未偵測到 4G 模組") \
    X(SETTINGS_NET_SIM_EXT, "外置卡", "External SIM", "外接卡") \
    X(SETTINGS_NET_SIM_EXT_HINT, "请在设备关机后更换外置卡，否则外置卡有概率损坏。", "Turn off the device before replacing the external SIM to avoid damaging the card.", "請在裝置關機後更換外置卡，否則外置卡有可能損壞。") \
    X(SETTINGS_NET_SIM_INT, "内置卡", "Internal SIM", "內建卡") \
    X(SETTINGS_NET_SIM_TASK_FAIL, "无法启动 SIM 切换任务", "Cannot start SIM switch task", "無法啟動 SIM 切換任務") \
    X(SETTINGS_NET_SIM_TITLE, "SIM 卡", "SIM", "SIM 卡") \
    X(SETTINGS_NET_SWITCHED_FMT, "已切换到%s", "Switched to %s", "已切換到%s") \
    X(SETTINGS_NET_SWITCH_SIM_FMT, "正在切换到%s…", "Switching to %s…", "正在切換到%s…") \
    X(SETTINGS_TEST_CELL_CANCELLED, "测试已取消", "Test cancelled", "測試已取消") \
    X(SETTINGS_TEST_CELL_CFUN0_FAIL, "无法关闭蜂窝网络", "Could not turn off 4G", "無法關閉蜂窩網路") \
    X(SETTINGS_TEST_CELL_CFUN1_FAIL, "无法恢复蜂窝网络", "Could not restore 4G", "無法恢復蜂窩網路") \
    X(SETTINGS_TEST_CELL_LOSS_FMT, "丢包 %d/%d", "Loss %d/%d", "丟包 %d/%d") \
    X(SETTINGS_TEST_CELL_MODEM_NOT_READY, "模组未就绪", "Modem not ready", "模組未就緒") \
    X(SETTINGS_TEST_CELL_MODEM_NO_RESP, "模组无响应", "Modem no response", "模組無反應") \
    X(SETTINGS_TEST_CELL_NEED_4G, "需切到4G模式", "Switch to 4G mode", "需切到4G模式") \
    X(SETTINGS_TEST_CELL_NO_RESOURCE, "资源不足", "Out of resources", "資源不足") \
    X(SETTINGS_TEST_CELL_NO_SIM, "未检测到SIM卡", "No SIM detected", "未偵測到SIM卡") \
    X(SETTINGS_TEST_CELL_PING_CMD_FAIL, "PING命令失败", "PING command failed", "PING指令失敗") \
    X(SETTINGS_TEST_CELL_PING_FAIL, "PING失败", "PING failed", "PING失敗") \
    X(SETTINGS_TEST_CELL_PING_OK, "PING成功", "PING OK", "PING成功") \
    X(SETTINGS_TEST_CELL_PING_WAIT_TIMEOUT, "PING等待超时", "PING wait timeout", "PING等待逾時") \
    X(SETTINGS_TEST_CELL_REG_REJECT, "网络注册被拒绝", "Registration rejected", "網路註冊被拒絕") \
    X(SETTINGS_TEST_CELL_SEARCH_TIMEOUT, "搜网超时", "Network search timeout", "搜網逾時") \
    X(SETTINGS_TEST_CELL_SIM_SWITCH_FAIL, "切换SIM失败", "SIM switch failed", "切換SIM失敗") \
    X(SETTINGS_TEST_CELL_SLOT_FAIL, "SIM槽位未生效", "SIM slot not applied", "SIM槽位未生效") \
    X(SETTINGS_TEST_CELL_TESTING, "测试中…", "Testing…", "測試中…") \
    X(SETTINGS_TEST_CELL_TEST_FAIL, "测试失败", "Test failed", "測試失敗") \
    X(SETTINGS_TEST_CELL_WAIT_RESOURCE, "等待资源…", "Waiting for resources…", "等待資源…") \
    X(SETTINGS_TEST_SIGNAL_BOARD_UNSUP, "板型不支持", "Board unsupported", "板型不支援") \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_FMT, "4G CSQ %2d", "4G CSQ %2d", "4G CSQ %2d") \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_UNKNOWN, "4G CSQ 未知", "4G CSQ unknown", "4G CSQ 未知") \
    X(SETTINGS_TEST_SIGNAL_CELL_UNAVAIL, "4G 不可用", "4G unavailable", "4G 不可用") \
    X(SETTINGS_TEST_SIGNAL_ICCID_TITLE, "ICCID：", "ICCID:", "ICCID：") \
    X(SETTINGS_TEST_SIGNAL_ICCID_UNKNOWN, "--", "--", "--") \
    X(SETTINGS_TEST_SIGNAL_READING, "读取中…", "Reading…", "讀取中…") \
    X(SETTINGS_TEST_SIGNAL_TITLE, "网络信号", "Signal", "網路訊號") \
    X(SETTINGS_TEST_SIGNAL_WIFI_DISCONNECTED, "WiFi 未连接", "Wi-Fi disconnected", "WiFi 未連線") \
    X(SETTINGS_TEST_SIGNAL_WIFI_READ_FAIL, "WiFi 读取失败", "Wi-Fi read failed", "WiFi 讀取失敗") \
    X(SETTINGS_TEST_SIGNAL_WIFI_RSSI_FMT, "WiFi %d dBm", "Wi-Fi %d dBm", "WiFi %d dBm") \
    X(SWITCH_TO_4G_NETWORK, "切换到 4G...", "To 4G...", "切換到 4G...") \
    X(SWITCH_TO_WIFI_NETWORK, "切换到 Wi-Fi...", "To Wi-Fi...", "切換到 Wi-Fi...") \
    X(SETTINGS_TAB_LOG, "日志", "Logs", "日誌") \
    X(SETTINGS_LOG_ON, "开启", "On", "開啟") \
    X(SETTINGS_LOG_OFF, "关闭", "Off", "關閉") \
    X(SETTINGS_LOG_CLEAR, "清除日志", "Clear logs", "清除日誌") \
    X(SETTINGS_LOG_CLEAR_CONFIRM, "确认清除所有本地日志？", "Clear all local logs?", "確認清除所有本機日誌？") \
    X(SETTINGS_LOG_CLEARING, "正在清理…", "Clearing…", "正在清理…") \
    X(SETTINGS_LOG_CLEAR_OK, "日志已清除", "Logs cleared", "日誌已清除") \
    X(SETTINGS_LOG_CLEAR_FAIL, "清理失败，请检查SD卡或稍后重试", "Clear failed. Check SD card or try again.", "清理失敗，請檢查SD卡或稍後重試") \
    X(SETTINGS_LOG_UPLOAD, "上传日志", "Upload logs", "上傳日誌") \
    X(SETTINGS_LOG_CONNECTING_NET, "正在连接网络", "Connecting to network", "正在連線網路") \
    X(SETTINGS_LOG_UPLOAD_COUNT_FMT, "已完成 %u，待上传 %u", "Completed %u, remaining %u", "已完成 %u，待上傳 %u") \
    X(SETTINGS_LOG_UPLOADING, "正在上传日志", "Uploading logs", "正在上傳日誌") \
    X(SETTINGS_LOG_UPLOAD_OK, "日志上传成功", "Logs uploaded", "日誌上傳成功") \
    X(SETTINGS_LOG_UPLOAD_FAIL, "日志上传失败，请重试", "Upload failed. Please retry", "日誌上傳失敗，請重試") \
    X(SETTINGS_LOG_UPLOAD_NO_FILE, "没有可上传的日志", "No logs to upload", "沒有可上傳的日誌") \
    X(SETTINGS_LOG_CANCELLING, "正在取消，请稍候", "Cancelling, please wait", "正在取消，請稍候") \
    X(SETTINGS_LOG_PREPARING, "正在准备日志", "Preparing logs", "正在準備日誌") \
    X(SETTINGS_LOG_SD_UNAVAILABLE, "SD卡不可用，请关闭虚拟U盘后重试", "SD unavailable. Disable USB disk and retry", "SD卡不可用，請關閉虛擬隨身碟後重試") \
    X(SETTINGS_LOG_NO_MEMORY, "内存不足，请稍后重试", "Not enough memory. Please retry later", "記憶體不足，請稍後重試") \
    X(HOME_APP_TASK, "每日清单", "Tasks", "每日清單") \
    X(HOME_APP_BOOK, "阅读", "Books", "閱讀") \
    X(HOME_APP_WALLPAPER, "壁纸", "Walls", "桌布") \
    X(HOME_APP_CLOUD, "传输", "Transfer", "傳輸") \
    X(HOME_APP_SETTINGS, "设置", "Settings", "設定") \
    X(HOME_APP_PHONE, "电话", "Phone", "電話") \
    X(HOME_APP_FILES, "文件管理", "Files", "檔案管理") \
    X(PHONE_END_CALL, "结束", "End", "結束") \
    X(PHONE_COLLAPSE_KEYPAD, "收起键盘", "Hide keypad", "收起鍵盤") \
    X(HOME_APP_SMS, "短信", "SMS", "簡訊") \
    X(SMS_ME, "我", "Me", "我") \
    X(SMS_SENT_STORE_FAILED, "已发送，但记录保存失败，请检查 SD 卡", "Sent, but history could not be saved. Check the SD card.", "已傳送，但紀錄儲存失敗，請檢查 SD 卡") \
    X(SMS_FILTER_UNREAD, "未读", "Unread", "未讀") \
    X(SMS_FILTER_READ, "已读", "Read", "已讀") \
    X(SMS_SEARCH_HINT, "搜索姓名、号码或短信", "Search messages", "搜尋姓名、號碼或簡訊") \
    X(SMS_SEARCH_TITLE, "搜索短信", "Search SMS", "搜尋簡訊") \
    X(SMS_SEARCH_MATCHES, "%u 条匹配会话", "%u matching conversations", "%u 條相符的對話") \
    X(SMS_NEW, "新建短信", "New SMS", "新增簡訊") \
    X(SMS_RECIPIENT, "收件人：", "To：", "收件人：") \
    X(SMS_RECIPIENT_HINT, "姓名或号码", "Name or number", "姓名或號碼") \
    X(SMS_INPUT_HINT, "输入短信", "Enter SMS", "輸入簡訊") \
    X(SMS_EMPTY, "暂无短信", "No messages yet", "尚無簡訊") \
    X(SMS_SEARCH_EMPTY, "未找到匹配的短信", "No matching messages.", "未找到相符的簡訊") \
    X(SMS_DELETE_TITLE, "删除短信会话?", "Delete SMS conversation?", "刪除簡訊對話？") \
    X(SMS_SENDING, "正在发送…", "Sending…", "正在傳送…") \
    X(SMS_SEND_OK, "已发送", "Sent", "已傳送") \
    X(SMS_SEND_FAILED, "发送失败", "Send failed", "傳送失敗") \
    X(SMS_NEED_4G, "Wi-Fi 模式无法发送短信\n请到设置中切换到 4G", "SMS needs 4G.\nSwitch to 4G in Settings.", "Wi-Fi 模式無法傳送簡訊\n請到設定中切換到 4G") \
    X(SMS_CELLULAR_OFF, "4G 已关闭，无法发送短信", "4G is off. Cannot send SMS.", "4G 已關閉，無法傳送簡訊") \
    X(SMS_TOO_LONG, "短信过长，已截断发送", "Message truncated for SMS length", "簡訊過長，已截斷傳送") \
    X(SMS_CONTENT_EMPTY, "请输入短信内容", "Enter a message", "請輸入簡訊內容") \
    X(PHONE_PREPARING, "正在检查网络…", "Checking network…", "正在檢查網路…") \
    X(PHONE_DIALING, "正在呼叫…", "Calling…", "正在呼叫…") \
    X(PHONE_ALERTING, "对方振铃中…", "Ringing…", "對方響鈴中…") \
    X(PHONE_ENDING, "正在挂断…", "Ending…", "正在掛斷…") \
    X(PHONE_ENDED, "通话已结束", "Call ended", "通話已結束") \
    X(PHONE_REMOTE_ENDED, "对方已挂断", "Call ended by the other party", "對方已掛斷") \
    X(PHONE_NEED_4G, "Wi-Fi 模式无法拨打电话\n请到设置中切换到 4G", "Calls need 4G.\nSwitch to 4G in Settings.", "Wi-Fi 模式無法撥打電話\n請到設定中切換到 4G") \
    X(PHONE_INTERNAL_SIM, "内置卡无法拨打电话\n请到设置中切换到外置卡", "The built-in SIM can't make calls.\nSwitch to the external SIM.", "內建卡無法撥打電話\n請到設定中切換到外接卡") \
    X(PHONE_SIM_NOT_READY, "SIM 卡未就绪，请检查外置卡", "SIM not ready. Check the external SIM.", "SIM 卡未就緒，請檢查外接卡") \
    X(PHONE_MODEM_BUSY, "4G 模块忙，请稍后重试", "4G module busy. Try again later.", "4G 模組暫忙，請稍後重試") \
    X(PHONE_DIAL_FAILED, "拨号失败", "Call failed", "撥號失敗") \
    X(PHONE_BUSY, "对方忙", "Line busy", "對方忙線中") \
    X(PHONE_NETWORK_LOST, "网络中断，通话已结束", "Network lost. Call ended.", "網路中斷，通話已結束") \
    X(PHONE_START_FAILED, "系统忙，请稍后重试", "System busy. Try again later.", "系統暫忙，請稍後重試") \
    X(PHONE_NO_VOLTE, "VoLTE 未注册，无法通话\n请确认 SIM 卡已开通 VoLTE", "VoLTE not registered.\nCheck that the SIM supports VoLTE.", "VoLTE 未註冊，無法通話\n請確認 SIM 卡已開通 VoLTE") \
    X(PHONE_AUDIO_ROUTE_FAILED, "音频切换失败，未拨号", "Audio switch failed; no call placed", "音訊切換失敗，未撥號") \
    X(PHONE_AUDIO_ERROR_FMT, "音频切换失败：%s（%d），未拨号", "Audio switch failed: %s (%d). No call placed.", "音訊切換失敗：%s（%d），未撥號") \
    X(PHONE_AUDIO_NOT_READY, "设备未就绪", "device not ready", "裝置未就緒") \
    X(PHONE_AUDIO_UNSUPPORTED, "设备不支持通话音频", "call audio unsupported", "裝置不支援通話音訊") \
    X(PHONE_AUDIO_TIMEOUT, "通信超时，请重试", "communication timed out; retry", "通訊逾時，請重試") \
    X(PHONE_AUDIO_IO, "通信异常，请重试", "communication error; retry", "通訊異常，請重試") \
    X(PHONE_TAB_CALLS, "通话", "Calls", "通話") \
    X(PHONE_TAB_CONTACTS, "通讯录", "Contacts", "通訊錄") \
    X(PHONE_TAB_DIALPAD, "拨号键盘", "Keypad", "撥號鍵盤") \
    X(PHONE_FILTER_MISSED, "未接", "Missed", "未接") \
    X(PHONE_DIR_OUT, "已拨", "Outgoing", "已撥") \
    X(PHONE_DIR_IN, "已接", "Incoming", "已接") \
    X(PHONE_CONTACTS_EMPTY, "暂无联系人\n点击右上角 + 新增", "No contacts.\nTap + to add one.", "尚無聯絡人\n點選右上角 + 新增") \
    X(PHONE_CONTACTS_SEARCH_HINT, "搜索姓名或号码", "Search name or number", "搜尋姓名或號碼") \
    X(PHONE_CONTACTS_SEARCH_EMPTY, "未找到匹配的联系人", "No matching contacts.", "未找到匹配的聯絡人") \
    X(PHONE_ADD_TITLE, "新增联系人", "New contact", "新增聯絡人") \
    X(PHONE_NAME, "姓名", "Name", "姓名") \
    X(PHONE_NUMBER, "手机号码", "Phone number", "手機號碼") \
    X(PHONE_NAME_HINT, "请输入姓名", "Enter a name", "請輸入姓名") \
    X(PHONE_NUMBER_HINT, "请输入手机号码", "Enter a phone number", "請輸入手機號碼") \
    X(PHONE_NUMBER_INVALID, "请输入正确的号码", "Enter a valid number", "請輸入正確的號碼") \
    X(PHONE_CONTACT_EXISTS, "该号码已在通讯录中", "This number is already saved", "該號碼已在通訊錄中") \
    X(PHONE_CONTACT_FULL, "通讯录已满", "Contacts are full", "通訊錄已滿") \
    X(PHONE_EDIT_TITLE, "修改联系人", "Edit contact", "修改聯絡人") \
    X(PHONE_CONTACT_NOT_FOUND, "联系人不存在", "Contact not found", "聯絡人不存在") \
    X(PHONE_CALLS_EMPTY, "暂无通话记录", "No calls yet", "尚無通話記錄") \
    X(PHONE_INCOMING_TITLE, "来电", "Incoming call", "來電") \
    X(PHONE_ANSWER, "接听", "Answer", "接聽") \
    X(PHONE_REJECT, "拒接", "Decline", "拒接") \
    X(PHONE_UNKNOWN_NUMBER, "未知号码", "Unknown number", "未知號碼") \
    X(PHONE_ANSWERING, "正在接听…", "Answering…", "正在接聽…") \
    X(PHONE_REJECTED, "已拒接", "Call declined", "已拒接") \
    X(PHONE_MISSED, "未接来电", "Missed call", "未接來電") \
    X(PHONE_ANSWER_FAILED, "接听失败", "Couldn't answer the call", "接聽失敗") \
    X(SETTINGS_TAB_INCOMING, "来电与通知", "Calls & notifications", "來電與通知") \
    X(SETTINGS_INCOMING_ALERT, "来电提醒", "Incoming call alerts", "來電提醒") \
    X(SETTINGS_INCOMING_RINGTONE, "来电铃声", "Ringtone", "來電鈴聲") \
    X(SETTINGS_INCOMING_VIBRATION, "来电震动", "Incoming vibration", "來電震動") \
    X(SETTINGS_INCOMING_AVAILABLE, "可用铃声", "Available ringtones", "可用鈴聲") \
    X(SETTINGS_INCOMING_NONE, "无", "None", "無") \
    X(SETTINGS_INCOMING_KEY_REJECT, "拒接后保持唤醒", "Stay awake after rejecting", "拒接後保持喚醒") \
    X(SETTINGS_KEYS_REJECT_CALL, "拒接来电", "Decline incoming call", "拒接來電") \
    X(SETTINGS_KEYS_HELP_REJECT_CALL, "振铃时拒接来电。来电设置中的「拒接后保持唤醒」默认开启；关闭后拒接并进入待机。其他状态执行同键的全局功能。", "Decline a ringing call. Stay awake after rejecting is enabled by default in Incoming call settings; turn it off to enter standby after rejecting. Outside ringing, use the same key's global action.", "響鈴時拒接來電。來電設定中的「拒接後保持喚醒」預設開啟；關閉後拒接並進入待機。其他狀態執行同鍵的全域功能。") \
    X(HOME_DATE_PLACEHOLDER, "--月--日", "--/--", "--月--日") \
    X(HOME_DATE_FMT, "%02d月%02d日", "%02d/%02d", "%02d月%02d日") \
    X(HOME_DATE_SLASH_PLACEHOLDER, "----.-.--", "----.-.--", "----.-.--") \
    X(HOME_DATE_SLASH_FMT, "%d.%d.%d", "%d.%d.%d", "%d.%d.%d") \
    X(HOME_WDAY_SUN, "周日", "Sun", "週日") \
    X(HOME_WDAY_MON, "周一", "Mon", "週一") \
    X(HOME_WDAY_TUE, "周二", "Tue", "週二") \
    X(HOME_WDAY_WED, "周三", "Wed", "週三") \
    X(HOME_WDAY_THU, "周四", "Thu", "週四") \
    X(HOME_WDAY_FRI, "周五", "Fri", "週五") \
    X(HOME_WDAY_SAT, "周六", "Sat", "週六") \
    X(BATTERY_NEED_CHARGE, "电量不足，请充电", "Low battery, please charge", "電量不足，請充電") \
    X(BATTERY_SHUTTING_DOWN, "当前电量过低，即将关机", "Battery critically low. Shutting down.", "目前電量過低，即將關機") \
    X(BATTERY_LOW_VOLTAGE_SHUTTING_DOWN, "当前电池电压过低，即将关机", "Battery voltage critically low. Shutting down.", "目前電池電壓過低，即將關機") \
    X(COMMON_UNKNOWN, "未知", "Unknown", "未知") \
    X(COMMON_CHECKING, "正在检查", "Checking", "正在檢查") \
    X(COMMON_COMPLETED, "已完成", "Completed", "已完成") \
    X(COMMON_PENDING, "未完成", "Pending", "未完成") \
    X(POWERED_OFF, "已关机", "Powered off", "已關機") \
    X(SETTINGS_TAB_NETWORK, "网络", "Network", "網路") \
    X(SETTINGS_TAB_THEME, "主题", "Theme", "主題") \
    X(SETTINGS_TAB_LANGUAGE, "语言", "Language", "語言") \
    X(SETTINGS_TAB_HAPTIC, "震动", "Haptic", "震動") \
    X(SETTINGS_SMS_VIBRATION, "短信震动", "SMS vibration", "簡訊震動") \
    X(SETTINGS_CHARGING_CURRENT, "充电电流", "Charge current", "充電電流") \
    X(SETTINGS_CHARGING_FAILED, "设置失败，请重试", "Could not apply setting. Try again.", "設定失敗，請重試") \
    X(SETTINGS_TAB_POWER, "电源", "Power", "電源") \
    X(SETTINGS_SCREEN_BLACK_DEPTH_TITLE, "黑色深度", "Black depth", "黑色深度") \
    X(SETTINGS_SCREEN_BLACK_DEPTH_DEFAULT, "默认", "Default", "預設") \
    X(SETTINGS_SCREEN_BLACK_DEPTH_MEDIUM, "中", "Medium", "中") \
    X(SETTINGS_SCREEN_BLACK_DEPTH_STRONG, "强", "Strong", "強") \
    X(SETTINGS_SCREEN_BLACK_DEPTH_HINT, "提高黑色深度可能影响屏幕寿命，并增加底色变化风险，建议优先使用默认档。", "Increasing black depth may affect display lifespan and cause background discoloration. Default is recommended.", "提高黑色深度可能影響螢幕壽命，並增加底色變化風險，建議優先使用預設等級。") \
    X(SETTINGS_VCOM_UNKNOWN, "未知", "Unknown", "未知") \
    X(SETTINGS_MANUAL_VCOM_TITLE, "手动 VCOM", "Manual VCOM", "手動 VCOM") \
    X(SETTINGS_MANUAL_VCOM_UNSET, "未设置", "Not set", "未設定") \
    X(SETTINGS_MANUAL_VCOM_CLEAR, "清除手动值", "Clear manual value", "清除手動值") \
    X(SETTINGS_MANUAL_VCOM_HINT, "无蓝牙校准记录时可用：以 50mV 步进调整并即时生效，保存在本机。手动值优先于黑色深度档位；过深可能影响屏幕寿命并使底色发灰。", "For panels without a Bluetooth calibration record: adjust in 50mV steps, applied immediately and stored on this device. Overrides black depth; too deep may affect lifespan and grey the background.", "無藍牙校準紀錄時可用：以 50mV 步進調整並即時生效，儲存在本機。手動值優先於黑色深度檔位；過深可能影響螢幕壽命並使底色發灰。") \
    X(SETTINGS_VCOM_MEASURE_TITLE, "硬件测量（实验）", "Hardware measure (experimental)", "硬體量測（實驗）") \
    X(SETTINGS_VCOM_MEASURE_TAP, "点按测量", "Tap to measure", "點按量測") \
    X(SETTINGS_VCOM_MEASURE_BUSY, "测量中…", "Measuring…", "量測中…") \
    X(SETTINGS_VCOM_MEASURE_FAIL, "测量失败", "Measure failed", "量測失敗") \
    X(SETTINGS_VCOM_MEASURE_SY, "SY7636A 不支持", "SY7636A unsupported", "SY7636A 不支援") \
    X(SETTINGS_VCOM_WRITE_OK, "VCOM 写入成功", "VCOM saved", "VCOM 寫入成功") \
    X(SETTINGS_VCOM_READ_OK, "VCOM 读取成功", "VCOM read successfully", "VCOM 讀取成功") \
    X(SETTINGS_VCOM_WRITE_FAILED, "VCOM 写入失败，请检查蓝牙芯片", "VCOM write failed; check the Bluetooth chip", "VCOM 寫入失敗，請檢查藍牙晶片") \
    X(SETTINGS_VCOM_READ_FAILED, "VCOM 读取失败，请检查蓝牙芯片", "VCOM read failed; check the Bluetooth chip", "VCOM 讀取失敗，請檢查藍牙晶片") \
    X(SETTINGS_VCOM_INVALID, "值异常：VCOM 绝对值须为 1.0～3.0V，步进 10mv", "Abnormal value: VCOM magnitude must be 1.0–3.0V, in 10mv steps", "值異常：VCOM 絕對值須為 1.0～3.0V，步進 10mv") \
    X(SETTINGS_TEST_VCOM_QUERY, "查询", "Query", "查詢") \
    X(SETTINGS_TEST_BT_VERSION, "VERSION", "VERSION", "VERSION") \
    X(SETTINGS_TEST_SD_CAP_FMT, "已用 %.1fGB / 总计 %.1fGB", "Used %.1fGB / Total %.1fGB", "已用 %.1fGB / 總計 %.1fGB") \
    X(SETTINGS_TEST_POWER_OFF, "关机", "Power off", "關機") \
    X(SETTINGS_TEST_MARGIN, "UI调节", "UI adjustment", "UI調節") \
    X(SETTINGS_SCREEN_MARGIN_TITLE, "UI 偏移（-20~20px）：即时生效并保存。", "UI offset (-20~20px): Applied and saved immediately.", "UI 偏移（-20~20px）：即時生效並儲存。") \
    X(SETTINGS_SCREEN_MARGIN_SET_OK, "设置成功", "Settings saved", "設定成功") \
    X(SETTINGS_SCREEN_MARGIN_RESET_OK, "恢复成功", "Defaults restored", "還原成功") \
    X(COMMON_SAVE_FAILED, "保存失败，请重试", "Could not save. Try again.", "儲存失敗，請重試") \
    X(SETTINGS_SCREEN_MARGIN_SAVE_FAILED, "保存失败，请重试", "Could not save. Try again.", "儲存失敗，請重試") \
    X(SETTINGS_SCREEN_MARGIN_SET_DEFAULT, "设为默认", "Set as default", "設為預設") \
    X(SETTINGS_SCREEN_MARGIN_RESET, "恢复默认", "Restore defaults", "還原預設") \
    X(SETTINGS_SCREEN_MARGIN_VALUE_FMT, "当前值：%d", "Current value: %d", "目前值：%d") \
    X(SETTINGS_SCREEN_MARGIN_TOP, "上移", "Up", "上移") \
    X(SETTINGS_SCREEN_MARGIN_BOTTOM, "下移", "Down", "下移") \
    X(SETTINGS_SCREEN_MARGIN_LEFT, "左移", "Left", "左移") \
    X(SETTINGS_SCREEN_MARGIN_RIGHT, "右移", "Right", "右移") \
    X(SETTINGS_TOUCH_CAL_TITLE, "触摸校准", "Touch calibration", "觸控校準") \
    X(SETTINGS_TOUCH_CAL_Y_OFFSET, "触摸 Y 偏移", "Touch Y offset", "觸控 Y 偏移") \
    X(SETTINGS_TOUCH_CAL_Y_SCALE, "触摸 Y 缩放", "Touch Y scale", "觸控 Y 縮放") \
    X(SETTINGS_TOUCH_CAL_RESET, "重设校准", "Reset calibration", "重設校準") \
    X(SETTINGS_SCREEN_FULL_REFRESH_COUNT, "全刷间隔", "Full refresh interval", "全螢幕更新間隔") \
    X(SETTINGS_SCREEN_FULL_REFRESH_HINT, "每隔指定次数刷新触发一次全刷", "Trigger a full refresh after the selected number of refreshes.", "每隔指定次數刷新觸發一次全螢幕更新") \
    X(SETTINGS_SCREEN_PAGE_EFFECT, "翻页效果", "Page transition", "翻頁效果") \
    X(SETTINGS_SCREEN_PAGE_WIPE, "推白翻页", "White wipe", "推白翻頁") \
    X(SETTINGS_SCREEN_PAGE_DIRECT, "直接刷新", "Direct refresh", "直接重新整理") \
    X(SETTINGS_SCREEN_REFRESH_TITLE, "刷新模式", "Refresh mode", "重新整理模式") \
    X(SETTINGS_SCREEN_REFRESH_CLEAR, "清晰", "Clear", "清晰") \
    X(SETTINGS_SCREEN_REFRESH_CLEAR_HINT, "细节更清晰，残影更少。", "Sharper detail, less ghosting.", "細節更清晰，殘影更少。") \
    X(SETTINGS_SCREEN_REFRESH_BALANCED_HINT, "兼顾画质与速度，可能加重残影。", "Balanced quality and speed; may increase ghosting.", "兼顧畫質與速度，可能加重殘影。") \
    X(SETTINGS_SCREEN_REFRESH_BALANCED, "均衡", "Balanced", "均衡") \
    X(SETTINGS_SCREEN_REFRESH_FAST, "快速", "Fast", "快速") \
    X(SETTINGS_SCREEN_REFRESH_FAST_HINT, "保留灰阶，响应更快；可能加重残影。", "Faster response with grayscale retained; may increase ghosting.", "保留灰階，反應更快；可能加重殘影。") \
    X(SETTINGS_TAB_FRONTLIGHT, "前光", "Frontlight", "前光") \
    X(SETTINGS_TAB_CONVERSATION, "对话", "Chat", "對話") \
    X(SETTINGS_TAB_BLUETOOTH, "蓝牙", "Bluetooth", "藍牙") \
    X(SETTINGS_PAGER, "翻页器", "Page turner", "翻頁器") \
    X(PAGER_SCANNING_SHORT, "正在扫描附近设备…", "Scanning nearby devices…", "正在掃描附近裝置…") \
    X(PAGER_SAVING, "正在保存…", "Saving…", "正在儲存…") \
    X(PAGER_AUTO, "自动连接翻页器", "Auto-connect page turner", "自動連線翻頁器") \
    X(PAGER_AUTO_HINT, "自动寻找附近翻页器，未找到时自动关闭", "Find nearby page turners automatically. Turns off if none is found.", "自動尋找附近翻頁器，未找到時自動關閉") \
    X(PAGER_AUTO_TIMEOUT, "无可用连接，自动连接已关闭。", "No available connection. Auto-connect is off.", "無可用連線，自動連線已關閉。") \
    X(PAGER_CURRENT, "当前连接", "Current connection", "目前連線") \
    X(PAGER_NEARBY, "附近可用", "Nearby", "附近可用") \
    X(PAGER_AWAY, "不在附近", "Not nearby", "不在附近") \
    X(PAGER_CONNECTED_TAG, "已连接", "Connected", "已連線") \
    X(PAGER_CONNECTING_TAG, "连接中", "Connecting", "連線中") \
    X(PAGER_FAILED_TAG, "连接失败", "Failed", "連線失敗") \
    X(PAGER_NOT_NEARBY, "设备不在附近，请重新打开设备管理", "Device not nearby. Reopen Devices to scan again.", "裝置不在附近，請重新開啟裝置管理") \
    X(PAGER_SAVED_FMT, "已保存设备（%d）", "Saved devices (%d)", "已儲存裝置（%d）") \
    X(PAGER_UNSAVED_FMT, "附近未保存（%d）", "Nearby, not saved (%d)", "附近未儲存（%d）") \
    X(PAGER_NO_UNSAVED, "附近没有未保存的翻页器", "No new page turners nearby", "附近沒有未儲存的翻頁器") \
    X(PAGER_LEARNING_FMT, "正在设置：%s", "Setting up: %s", "正在設定：%s") \
    X(SETTINGS_PAGER_MANAGE, "设备管理", "Devices", "裝置管理") \
    X(SETTINGS_PAGER_SUPPORT, "设备支持", "Supported devices", "支援的裝置") \
    X(SETTINGS_PAGER_CUSTOMIZE, "按键自定义", "Button mapping", "按鍵自訂") \
    X(SETTINGS_PAGER_NO_SAVED, "尚无已保存设备，点击附近翻页器连接后将自动保存。", "No saved devices. Connect a nearby page turner to save it.", "尚無已儲存裝置，點選附近翻頁器連線後將自動儲存。") \
    X(SETTINGS_PAGER_CONNECT, "连接", "Connect", "連線") \
    X(SETTINGS_PAGER_FORGET, "忘记设备", "Forget device", "忘記裝置") \
    X(SETTINGS_PAGER_FORGET_HINT, "忘记后将清除该设备的配对信息和按键设置。", "Forgetting this device removes its pairing information and button mappings.", "忘記後將清除該裝置的配對資訊和按鍵設定。") \
    X(SETTINGS_PAGER_PREVIOUS, "上一页", "Previous page", "上一頁") \
    X(SETTINGS_PAGER_NEXT, "下一页", "Next page", "下一頁") \
    X(SETTINGS_PAGER_NEED_CONNECTION, "请先在设备管理中连接翻页器", "Connect a page turner in Devices first.", "請先在裝置管理中連線翻頁器") \
    X(SETTINGS_PAGER_BINDING, "%s%s按键 %c", "%s%sButton %c", "%s%s按鍵 %c") \
    X(SETTINGS_PAGER_UNSET, "未设置", "Not set", "未設定") \
    X(SETTINGS_PAGER_PAGE_HINT, "默认 A 上一页、B 下一页\n无需学习即可使用。", "Defaults: A previous, B next.\nLearning is optional.", "預設 A 上一頁、B 下一頁\n無需學習即可使用。") \
    X(SETTINGS_PAGER_PRESS, "请短按一次目标按键", "Tap the button you want to use.", "請短按一次目標按鍵") \
    X(SETTINGS_PAGER_RELEARN, "重新学习", "Learn again", "重新學習") \
    X(SETTINGS_PAGER_CLEAR, "清除绑定", "Clear mapping", "清除綁定") \
    X(SETTINGS_PAGER_CLEAR_CONFIRM_FMT, "确认清除「%s」的按键绑定？", "Clear the button mapping for “%s”?", "確認清除「%s」的按鍵綁定？") \
    X(SETTINGS_PAGER_SAVE, "保存", "Save", "儲存") \
    X(SETTINGS_PAGER_SAVE_ERROR, "操作失败，请重试", "Operation failed. Try again.", "操作失敗，請重試") \
    X(SETTINGS_PAGER_LEARNED, "已识别：按键 %c\n用于：%s%s", "Detected: button %c\nAction: %s%s", "已識別：按鍵 %c\n用於：%s%s") \
    X(SETTINGS_PAGER_REPLACE_HINT, "\n此按键原有的翻页绑定将被替换。", "\nThis replaces the other page-turn mapping for this button.", "\n此按鍵原有的翻頁綁定將被替換。") \
    X(SETTINGS_PAGER_TIMEOUT, "未识别到按键，请重新学习", "No button detected. Try learning again.", "未識別到按鍵，請重新學習") \
    X(SETTINGS_PAGER_DISCONNECT, "断开连接", "Disconnect", "中斷連線") \
    X(SETTINGS_PAGER_STARTING, "正在启用蓝牙…", "Starting Bluetooth…", "正在啟用藍牙…") \
    X(SETTINGS_PAGER_EMPTY, "未找到翻页器，请开启后重新扫描", "No page turner found. Turn it on and scan again.", "未找到翻頁器，請開啟後重新掃描") \
    X(SETTINGS_TAB_DATETIME, "日期与时间", "Date & Time", "日期與時間") \
    X(SETTINGS_DATETIME_AUTO_TIME, "自动校准时间", "Automatic date & time", "自動校準時間") \
    X(SETTINGS_DATETIME_AUTO_TIME_HINT, "设备可通过网络自动校准日期与时间", "The device can set the date and time automatically over the network", "裝置可透過網路自動校準日期與時間") \
    X(SETTINGS_DATETIME_SYNC_NOW, "立即校准时间", "Sync time now", "立即校準時間") \
    X(SETTINGS_DATETIME_MANUAL_TIME, "设置日期与时间", "Set date & time", "設定日期與時間") \
    X(SETTINGS_DATETIME_MANUAL_DISABLED, "关闭自动校准后可设置", "Turn off automatic sync to set manually", "關閉自動校準後可設定") \
    X(SETTINGS_DATETIME_CURRENT_TZ, "时区", "Time zone", "時區") \
    X(SETTINGS_DATETIME_MANUAL_TZ, "设置时区", "Set time zone", "設定時區") \
    X(SETTINGS_DATETIME_SYNC_TIME_OK, "校准时间成功", "Time calibrated", "校準時間成功") \
    X(SETTINGS_DATETIME_SYNC_FAIL, "校准失败，请稍后重试", "Sync failed. Try again later", "校準失敗，請稍後重試") \
    X(SETTINGS_DATETIME_SET_RTC_WARN, "时间已设置，重启后可能无法保留", "Time set, but it may not keep after reboot", "時間已設定，重新啟動後可能無法保留") \
    X(SETTINGS_DATETIME_BEIJING, "北京时间", "Beijing time", "台北時間") \
    X(SETTINGS_DATETIME_YEAR, "年", "Year", "年") \
    X(SETTINGS_DATETIME_MONTH, "月", "Month", "月") \
    X(SETTINGS_DATETIME_DAY, "日", "Day", "日") \
    X(SETTINGS_DATETIME_HOUR, "时", "Hour", "時") \
    X(SETTINGS_DATETIME_MINUTE, "分", "Minute", "分") \
    X(SETTINGS_TAB_TEST, "测试", "Test", "測試") \
    X(SETTINGS_THEME_MODE, "显示模式", "Display mode", "顯示模式") \
    X(SETTINGS_THEME_DAY, "白天模式", "Day mode", "白天模式") \
    X(SETTINGS_THEME_NIGHT, "黑夜模式", "Night mode", "黑夜模式") \
    X(SETTINGS_THEME_NIGHT_HINT, "黑夜模式建议搭配清晰模式使用，且可能加重残影", "Night mode is recommended with Clear refresh mode and may increase ghosting.", "黑夜模式建議搭配清晰模式使用，且可能加重殘影") \
    X(QUICK_FULL_REFRESH, "全刷", "Full", "全螢幕更新") \
    X(QUICK_BALANCE, "Tokens", "Tokens", "Tokens") \
    X(QUICK_BALANCE_EMPTY, "余额不足，请到手机应用及时充值", "Insufficient balance. Please recharge in the app.", "餘額不足，請到手機應用程式及時儲值") \
    X(QUICK_THEME_DAY, "白天", "Day", "白天") \
    X(QUICK_THEME_NIGHT, "黑夜", "Night", "黑夜") \
    X(SETTINGS_THEME_TITLE, "首页样式", "Home style", "首頁樣式") \
    X(SETTINGS_THEME_PIXEL, "像素视界", "Pixel Vision", "畫素視界") \
    X(HOME_PIXEL_TODAY, "今日事项", "Today", "今日事項") \
    X(HOME_PIXEL_DAY_NOTE, "诸事皆宜", "A good day", "諸事皆宜") \
    X(HOME_PIXEL_READ, "阅读", "Read", "閱讀") \
    X(HOME_PIXEL_NOTES, "便签", "Notes", "便籤") \
    X(SETTINGS_THEME_WHITE, "纯白背景", "White background", "純白背景") \
    X(SETTINGS_THEME_GRAY, "网点灰底", "Dotted gray", "網點灰底") \
    X(SETTINGS_THEME_BORDER, "黑色描边", "Black border", "黑色描邊") \
    X(SETTINGS_THEME_SLASH, "斜切棋盘", "Slash grid", "斜切棋盤") \
    X(SETTINGS_LANG_TITLE, "系统语言", "System language", "系統語言") \
    X(SETTINGS_IME_TITLE, "输入法", "Input methods", "輸入法") \
    X(SETTINGS_IME_HINT, "至少保留一种；取消当前使用中的输入法时，自动切到第一个已勾选的。", "Keep at least one. If the current input method is unchecked, the first checked one is used.", "至少保留一種；取消目前使用中的輸入法時，自動切到第一個已勾選的。") \
    X(SETTINGS_LANG_ZH_CN, "简体中文", "简体中文", "簡體中文") \
    X(SETTINGS_LANG_EN_US, "English", "English", "English") \
    X(BINDING_TITLE, "绑定", "Linking", "綁定") \
    X(DEVICE_BIND_TITLE, "设备绑定", "Device linking", "裝置綁定") \
    X(DEVICE_BIND_STATUS, "绑定状态", "Link status", "綁定狀態") \
    X(DEVICE_PROFILE_FETCHING, "正在获取用户信息", "Fetching user information", "正在取得使用者資訊") \
    X(DEVICE_BOUND, "已绑定", "Linked", "已綁定") \
    X(DEVICE_UNBOUND, "未绑定", "Not linked", "未綁定") \
    X(DEVICE_CODE, "绑定码", "Linking code", "綁定碼") \
    X(DEVICE_CODE_HINT, "请在 CloudZao App 或小程序中输入以上绑定码。", "Enter the code above in the CloudZao app or mini program.", "請在 CloudZao App 或小程式中輸入以上綁定碼。") \
    X(DEVICE_DOWNLOAD_APP, "扫码下载 App", "Scan to download the app", "掃描 QR Code 下載 App") \
    X(DEVICE_DOWNLOAD_APP_STEP, "1. 扫码下载 App", "1. Scan to download the app", "1. 掃描 QR Code 下載 App") \
    X(DEVICE_SCAN_LINK, "2. 使用 App 扫码绑定设备", "2. Scan with the app to link your device", "2. 使用 App 掃描 QR Code 綁定裝置") \
    X(DEVICE_DOWNLOAD_CLOUDZAO, "扫码下载 CloudZao App", "Scan to download the CloudZao app", "掃描 QR Code 下載 CloudZao App") \
    X(SETTINGS_ONBOARDING, "开机引导", "Setup guide", "開機引導") \
    X(ONBOARDING_LANG_HINT, "请选择系统语言。", "Select your system language.", "請選擇系統語言。") \
    X(ONBOARDING_NETWORK_HINT, "请连接网络，也可稍后在设置中连接。", "Connect now or later in Settings.", "請連線網路，也可稍後在設定中連線。") \
    X(ONBOARDING_NETWORK_SELECT, "选择网络", "Select network", "選擇網路") \
    X(ONBOARDING_SKIP, "暂时跳过", "Skip for now", "暫時跳過") \
    X(ONBOARDING_NEXT, "下一步", "Next", "下一步") \
    X(ONBOARDING_DONE_TITLE, "设置完成", "Setup complete", "設定完成") \
    X(ONBOARDING_DONE_HINT, "之后可随时在设置中修改这些选项。", "You can change these options at any time in Settings.", "之後可隨時在設定中修改這些選項。") \
    X(ONBOARDING_START, "开始使用", "Get started", "開始使用") \
    X(SETTINGS_HAPTIC_TITLE, "震动反馈", "Haptic feedback", "震動回饋") \
    X(SETTINGS_HAPTIC_INTENSITY_TITLE, "震动强度", "Intensity", "震動強度") \
    X(SETTINGS_HAPTIC_WEAK, "弱", "Weak", "弱") \
    X(SETTINGS_HAPTIC_MEDIUM, "中", "Medium", "中") \
    X(SETTINGS_HAPTIC_STRONG, "强", "Strong", "強") \
    X(SETTINGS_POWER_SECONDS_FMT, "%d 秒", "%d s", "%d 秒") \
    X(SETTINGS_POWER_30_SEC, "30 秒", "30 s", "30 秒") \
    X(SETTINGS_POWER_60_SEC, "60 秒", "60 s", "60 秒") \
    X(SETTINGS_POWER_120_SEC, "120 秒", "120 s", "120 秒") \
    X(SETTINGS_POWER_OFF_NEVER, "永不", "Never", "永不") \
    X(SETTINGS_POWER_CPU_MODE_TITLE, "CPU 模式", "CPU mode", "CPU 模式") \
    X(SETTINGS_POWER_CPU_SAVING, "省电模式", "Power saving", "省電模式") \
    X(SETTINGS_POWER_CPU_NORMAL, "正常模式", "Normal", "正常模式") \
    X(SETTINGS_POWER_CPU_PERFORMANCE, "性能模式", "Performance", "效能模式") \
    X(SETTINGS_POWER_CPU_SAVING_HINT, "动态调节 CPU 频率，优先降低功耗，响应变慢。", "Adjusts CPU frequency dynamically to reduce power consumption, with slower responses.", "動態調節 CPU 頻率，優先降低耗電，反應變慢。") \
    X(SETTINGS_POWER_CPU_NORMAL_HINT, "动态调节 CPU 频率，优先保证操作流畅。", "Adjusts CPU frequency dynamically to prioritize smooth operation.", "動態調節 CPU 頻率，優先保證操作流暢。") \
    X(SETTINGS_POWER_CPU_PERFORMANCE_HINT, "CPU 持续以最高频率运行，响应更快，功耗更高。", "Keeps the CPU at maximum frequency for faster responses and higher power consumption.", "CPU 持續以最高頻率執行，反應更快，耗電更高。") \
    X(SETTINGS_POWER_NET_GRACE_TITLE, "空闲保网", "Keep network when idle", "空閒保網") \
    X(SETTINGS_POWER_NET_GRACE_HINT, "无联网需求后继续保持联网的时间", "Time to stay online after network access is no longer needed", "無連線需求後繼續保持連線的時間") \
    X(SETTINGS_POWER_STANDBY_TITLE, "浅睡待机", "Light sleep", "淺睡待機") \
    X(SETTINGS_POWER_STANDBY_HINT, "无操作 %s 后进入浅睡待机", "Enters light sleep after %s of inactivity", "無操作 %s 後進入淺睡待機") \
    X(SETTINGS_POWER_OFF_TITLE, "待机自动关机", "Power off in standby", "待機自動關機") \
    X(SETTINGS_POWER_30_MIN, "30 分钟", "30 min", "30 分鐘") \
    X(SETTINGS_POWER_1_HOUR, "1 小时", "1 hour", "1 小時") \
    X(SETTINGS_POWER_3_HOURS, "3 小时", "3 hours", "3 小時") \
    X(SETTINGS_POWER_24_HOURS, "24 小时", "24 hours", "24 小時") \
    X(SETTINGS_POWER_OFF_HINT, "待机累计达到时长后自动关机", "Powers off after the total time in standby", "待機累計達到時長後自動關機") \
    X(SETTINGS_READ_COVER_TITLE, "阅读中待机", "Standby while reading", "閱讀中待機") \
    X(SETTINGS_READ_COVER_OFF, "沿用壁纸待机", "Use wallpaper standby", "沿用桌布待機") \
    X(SETTINGS_READ_COVER_ONLY, "纯封面", "Cover only", "純封面") \
    X(SETTINGS_READ_COVER_INFO, "封面+信息卡", "Cover + info cards", "封面＋資訊卡") \
    X(SETTINGS_READ_COVER_PROGRESS, "封面+书名进度", "Cover + title & progress", "封面＋書名進度") \
    X(SETTINGS_READ_COVER_TODOS, "信息卡显示清单", "Show list on info cards", "資訊卡顯示清單") \
    X(SETTINGS_READ_COVER_HINT, "阅读中优先显示当前书籍封面；无封面或非阅读时沿用壁纸/经典待机，关机画面不受影响", "While reading, the book cover takes priority; without a cover or when not reading, the wallpaper/classic standby is used. The power-off screen is unaffected", "閱讀中優先顯示目前書籍封面；無封面或非閱讀時沿用桌布／經典待機，關機畫面不受影響") \
    X(SETTINGS_CONV_TITLE, "语音播报", "Voice playback", "語音播報") \
    X(SETTINGS_CONV_PARSE_FAIL, "响应解析失败", "Response parse failed", "回應解析失敗") \
    X(SETTINGS_CONV_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗") \
    X(SETTINGS_CONV_MISSING_ENABLED, "缺少 enabled", "Missing enabled", "缺少 enabled") \
    X(COMMON_NO_NETWORK, "无网络", "No network", "無網路") \
    X(SETTINGS_CONV_NO_NETWORK, "无网络", "No network", "無網路") \
    X(SETTINGS_CONV_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗") \
    X(SETTINGS_CONV_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒") \
    X(SETTINGS_CONV_ENABLING, "正在开启…", "Enabling…", "正在開啟…") \
    X(SETTINGS_CONV_DISABLING, "正在关闭…", "Disabling…", "正在關閉…") \
    X(SETTINGS_CONV_BUSY, "忙，请稍候", "Busy, please wait", "忙，請稍候") \
    X(SETTINGS_CONV_CONNECTING, "连接网络…", "Connecting…", "連線網路…") \
    X(SETTINGS_TAB_PERSON, "人员与记忆", "People & memory", "人員與記憶") \
    X(SETTINGS_CONV_PERSON_MANAGE, "管理人员与记忆", "Manage people & memory", "管理人員與記憶") \
    X(PERSON_SECTION_LIST, "人员名单", "People", "人員清單") \
    X(PERSON_ADD, "新增人员", "Add person", "新增人員") \
    X(PERSON_DEFAULT_BADGE, "默认", "Default", "預設") \
    X(PERSON_SECTION_DEFAULT, "默认对话", "Default conversation", "預設對話") \
    X(PERSON_MODE_FIXED, "固定默认人员", "Fixed default person", "固定預設人員") \
    X(PERSON_MODE_FIXED_DEFAULT, "固定默认对话", "Fixed default conversation", "固定預設對話") \
    X(PERSON_MODE_ASK, "每次询问", "Ask each time", "每次詢問") \
    X(PERSON_SECTION_GUEST, "访客模式", "Guest mode", "訪客模式") \
    X(PERSON_GUEST_TOGGLE, "允许访客对话", "Allow guest conversations", "允許訪客對話") \
    X(PERSON_GUEST_HINT, "访客对话不读取也不保存记忆。", "Guest conversations neither read nor save memory.", "訪客對話不讀取也不保存記憶。") \
    X(PERSON_GUEST_NAME, "访客", "Guest", "訪客") \
    X(PERSON_PICKER_TITLE, "谁在对话？", "Who is talking?", "誰在對話？") \
    X(PERSON_PICKER_CURRENT, "当前", "Current", "目前") \
    X(PERSON_PICKER_TIMEOUT_HINT, "未选择时将以默认人员进入对话。", "Without a choice, the default person is used.", "未選擇時將以預設人員進入對話。") \
    X(PERSON_STRIP_SWITCH, "切换", "Switch", "切換") \
    X(PERSON_STRIP_NO_PEOPLE, "尚未新增人员", "No people yet", "尚未新增人員") \
    X(PERSON_DEFAULT_NAME, "默认对话", "Default conversation", "預設對話") \
    X(PERSON_NONE_HINT, "尚未新增人员，请至设置＞对话＞人员与记忆新增。", "No people yet. Add them in Settings > Chat > People & memory.", "尚未新增人員，請至設定＞對話＞人員與記憶新增。") \
    X(PERSON_ACTION_SET_DEFAULT, "设为默认对话", "Set as default", "設為預設對話") \
    X(PERSON_ACTION_RENAME, "改名", "Rename", "改名") \
    X(PERSON_ACTION_COLOR, "更换标记", "Change marker", "更換標記") \
    X(PERSON_MARKER_0, "实心圆", "Solid circle", "實心圓") \
    X(PERSON_MARKER_1, "空心圆", "Hollow circle", "空心圓") \
    X(PERSON_MARKER_2, "实心方", "Solid square", "實心方") \
    X(PERSON_MARKER_3, "空心方", "Hollow square", "空心方") \
    X(PERSON_MARKER_4, "半圆", "Half circle", "半圓") \
    X(PERSON_MARKER_5, "圆环点", "Ring dot", "圓環點") \
    X(PERSON_MARKER_6, "菱形", "Diamond", "菱形") \
    X(PERSON_MARKER_7, "方框点", "Square dot", "方框點") \
    X(PERSON_ACTION_DELETE, "删除人员", "Delete person", "刪除人員") \
    X(PERSON_DELETE_CONFIRM_FMT, "确定要删除「%s」吗？其对话记忆将不再被使用。", "Delete \"%s\"? Their conversation memory will no longer be used.", "確定要刪除「%s」嗎？其對話記憶將不再被使用。") \
    X(PERSON_NAME_HINT, "输入人员名称", "Enter a name", "輸入人員名稱") \
    X(PERSON_NAME_EMPTY, "名称不可空白", "Name must not be empty", "名稱不可空白") \
    X(PERSON_LIMIT, "已达人员上限", "Person limit reached", "已達人員上限") \
    X(PERSON_SAVE_FAIL, "保存失败，请重试", "Save failed, please retry", "儲存失敗，請重試") \
    X(PERSON_SWITCHED_FMT, "已切换为 %s", "Switched to %s", "已切換為 %s") \
    X(PERSON_SETTINGS_HINT, "人员与记忆设置保存在设备与家中服务器。", "People and memory settings are stored on this device and your home server.", "人員與記憶設定保存在裝置與家中伺服器。") \
    X(PERSON_PIN_CLEAR, "清除", "Clear", "清除") \
    X(PERSON_PIN_BACKSPACE, "退格", "Delete", "退格") \
    X(PERSON_PIN_SET, "设置 PIN", "Set PIN", "設定 PIN") \
    X(PERSON_PIN_CHANGE, "更改 PIN", "Change PIN", "變更 PIN") \
    X(PERSON_PIN_REMOVE, "移除 PIN", "Remove PIN", "移除 PIN") \
    X(PERSON_PIN_TITLE_FMT, "输入「%s」的 PIN", "Enter PIN for \"%s\"", "輸入「%s」的 PIN") \
    X(PERSON_PIN_NEW_TITLE, "设置新的 PIN", "Set a new PIN", "設定新的 PIN") \
    X(PERSON_PIN_CONFIRM_TITLE, "再次输入 PIN 确认", "Enter PIN again to confirm", "再次輸入 PIN 確認") \
    X(PERSON_PIN_OLD_TITLE, "输入当前的 PIN", "Enter current PIN", "輸入目前的 PIN") \
    X(PERSON_PIN_HINT, "4 位数字", "4 digits", "4 位數字") \
    X(PERSON_PIN_WRONG, "PIN 错误，请重试", "Wrong PIN, try again", "PIN 錯誤，請再試一次") \
    X(PERSON_PIN_MISMATCH, "两次输入不一致，请重新设置", "PINs do not match, set again", "兩次輸入不一致，請重新設定") \
    X(PERSON_PIN_TOO_MANY, "错误次数过多，请重新选择", "Too many wrong attempts, choose again", "錯誤次數過多，請重新選擇") \
    X(PERSON_PIN_REMOVE_CONFIRM_FMT, "确定要移除「%s」的 PIN 吗？", "Remove the PIN for \"%s\"?", "確定要移除「%s」的 PIN 嗎？") \
    X(PERSON_PIN_SET_DONE, "PIN 已设置", "PIN set", "PIN 已設定") \
    X(PERSON_PIN_REMOVED, "PIN 已移除", "PIN removed", "PIN 已移除") \
    X(PERSON_MEMORY_VIEW, "查看记忆", "View memory", "查看記憶") \
    X(PERSON_MEMORY_CLEAR, "清除记忆", "Clear memory", "清除記憶") \
    X(PERSON_MEMORY_CLEAR_CONFIRM_FMT, "确定要清除「%s」的对话记忆吗？清除后无法恢复。", "Clear the conversation memory for \"%s\"? This cannot be undone.", "確定要清除「%s」的對話記憶嗎？清除後無法復原。") \
    X(PERSON_MEMORY_CLEARED, "记忆已清除", "Memory cleared", "記憶已清除") \
    X(PERSON_MEMORY_EMPTY, "尚无记忆", "No memory yet", "尚無記憶") \
    X(PERSON_MEMORY_LOADING, "加载中", "Loading", "載入中") \
    X(PERSON_MEMORY_OFFLINE, "无法连接，记忆暂时无法显示", "Cannot connect; memory is unavailable right now", "無法連線，記憶暫時無法顯示") \
    X(PERSON_MEMORY_LAST_TOPIC_FMT, "上次：%s", "Last: %s", "上次：%s") \
    X(PERSON_MEMORY_TITLE_FMT, "「%s」的记忆", "Memory of \"%s\"", "「%s」的記憶") \
    X(SETTINGS_STORAGE_PC_BUSY, "内存卡：电脑使用中", "SD: in use by PC", "記憶卡：電腦使用中") \
    X(SETTINGS_STORAGE_INSERTED, "内存卡：已插入，正在检测容量...", "SD: inserted, checking capacity...", "記憶卡：已插入，正在偵測容量...") \
    X(SETTINGS_STORAGE_MISSING, "内存卡：未检测到", "SD: not detected", "記憶卡：未偵測到") \
    X(SETTINGS_STORAGE_CAP_FMT, "内存卡：%.1fGB/%.1fGB", "SD: %.1fGB/%.1fGB", "記憶卡：%.1fGB/%.1fGB") \
    X(SETTINGS_STORAGE_CAP_FAIL, "容量：读取失败", "Capacity: read failed", "容量：讀取失敗") \
    X(SETTINGS_STORAGE_USB_OFF, "停用模拟 U 盘", "Disable USB disk", "停用模擬隨身碟") \
    X(SETTINGS_STORAGE_USB_ON, "启用模拟 U 盘", "Enable USB disk", "啟用模擬隨身碟") \
    X(SETTINGS_STORAGE_USB_DISABLED, "当前固件未启用模拟 U 盘", "USB disk not enabled in this firmware", "目前韌體未啟用模擬隨身碟") \
    X(SETTINGS_STORAGE_USB_HINT_IDLE, "启用后电脑可以将本机识别为U盘", "After enabling, a PC can see this device as a USB drive", "啟用後電腦可以將本機識別為隨身碟") \
    X(SETTINGS_STORAGE_USB_HINT_SWITCHING, "正在切换，请稍候…", "Switching, please wait…", "正在切換，請稍候…") \
    X(SETTINGS_STORAGE_USB_HINT_ENABLING, "正在启用模拟 U 盘…", "Enabling USB disk…", "正在啟用模擬隨身碟…") \
    X(SETTINGS_STORAGE_USB_HINT_DISABLING, "正在停用模拟 U 盘…", "Disabling USB disk…", "正在停用模擬隨身碟…") \
    X(SETTINGS_STORAGE_USB_HINT_HOST, "已启用虚拟U盘，停用前请先弹出", "Enabled, open it on the PC\nEject before turning it off", "已啟用虛擬隨身碟，停用前請先彈出") \
    X(SETTINGS_STORAGE_USB_HINT_LOCAL, "已启用，主机未占用；点停用恢复 USB 调试", "Enabled — host idle; disable to restore USB debug", "已啟用，主機未佔用；點選停用可還原 USB 除錯") \
    X(SETTINGS_STORAGE_USB_HINT_ENABLE_FAIL, "启用失败，请检查 USB 线并重试", "Enable failed — check USB cable and retry", "啟用失敗，請檢查 USB 線並重試") \
    X(SETTINGS_STORAGE_USB_HINT_DISABLE_FAIL, "停用失败，请先在电脑上弹出 U 盘", "Disable failed — eject the disk on PC first", "停用失敗，請先在電腦上彈出隨身碟") \
    X(SETTINGS_STORAGE_USB_HINT_NO_SD, "未检测到内存卡", "No SD card detected", "未偵測到記憶卡") \
    X(SETTINGS_STORAGE_USB_HINT_FORMAT, "内存卡需要格式化 (FAT32)", "SD card needs formatting (FAT32)", "記憶卡需要格式化 (FAT32)") \
    X(SETTINGS_STORAGE_USB_HINT_HOST_BUSY, "操作失败，请先在电脑上弹出 U 盘", "Failed — eject the disk on PC first", "操作失敗，請先在電腦上彈出隨身碟") \
    X(NETWORK_SWITCH_CONFIRM, "确认", "Confirm", "確認") \
    X(NETWORK_SWITCH_CONFIRM_FMT, "是否切换至 %s？\n切换后设备将重启。", "Switch to %s?\nThe device will restart.", "是否切換至 %s？\n切換後裝置將重新啟動。") \
    X(SIM_QUERYING, "正在查询 SIM 卡，请稍候…", "Checking SIM. Please wait…", "正在查詢 SIM 卡，請稍候…") \
    X(SIM_QUERY_FAILED, "SIM 卡查询失败，请重试", "SIM query failed. Try again.", "SIM 卡查詢失敗，請重試") \
    X(CELLULAR_NETWORK, "蜂窝网络", "Cellular network", "行動網路") \
    X(CELLULAR_DISABLED, "4G 已关闭，请先在下拉面板开启", "4G is off. Enable it in quick controls.", "4G 已關閉，請先在快捷面板開啟") \
    X(BT_MODE_TITLE, "工作模式", "Operating mode", "工作模式") \
    X(BT_NAME_TITLE, "蓝牙名称", "Bluetooth name", "藍牙名稱") \
    X(BT_RESET_TITLE, "蓝牙复位", "Bluetooth reset", "藍牙重設") \
    X(BT_RESET_ACTION, "点击复位蓝牙芯片", "Tap to reset Bluetooth chip", "點選重設藍牙晶片") \
    X(BT_MODE_FEATURES, "模式特有功能", "Mode-specific features", "模式特有功能") \
    X(BT_HELP, "说明", "Help", "說明") \
    X(BT_MODE_HELP_TITLE, "模式与功能说明", "Modes and features", "模式與功能說明") \
    X(BT_MODE1_HELP, "使用本机麦克风和扬声器，无需配对蓝牙设备。\n选择本机音频后，即可使用设备上的语音和音频功能；从其他模式切回时，声音恢复由本机播放。", "Use the built-in microphone and speaker without Bluetooth pairing.\nSelect Local audio to use voice and audio features on the device. Switching back from another mode restores playback through the built-in speaker.", "使用本機麥克風和喇叭，無需配對藍牙裝置。\n選擇本機音訊後，即可使用裝置上的語音和音訊功能；從其他模式切回時，聲音恢復由本機播放。") \
    X(BT_MODE2_HELP, "将设备声音播放到蓝牙音箱或耳机。\n先让音箱或耳机进入配对状态，选择蓝牙发送，再进入蓝牙设备管理。进入后会自动扫描附近设备；点附近设备可直接连接。我的设备可进入详情，查看连接状态，并选择连接或忘记设备。", \
      "Play device audio through a Bluetooth speaker or headset.\nPut it in pairing mode, select Bluetooth transmit, then open Bluetooth device manager. Nearby devices are scanned automatically; tap one to connect. Open a saved device to check status, then connect or forget it.", "將裝置聲音播放到藍牙音箱或耳機。\n先讓音箱或耳機進入配對狀態，選擇藍牙傳送，再進入藍牙裝置管理。進入後會自動掃描附近裝置；點選附近裝置可直接連線。我的裝置可進入詳情，查看連線狀態，並選擇連線或忘記裝置。") \
    X(BT_MODE3_HELP, "将设备作为蓝牙音箱，接收手机等设备的声音。\n选择蓝牙接收后，在手机等设备的蓝牙设置中查找并连接本页显示的蓝牙名称，再从手机播放音频。音源和播放控制由手机等发送设备管理。", "Use this device as a Bluetooth speaker for a phone or another audio source.\nSelect Bluetooth receive, pair from the source's Bluetooth settings using the name shown on this page, then play audio. Control playback on the source device.", "將裝置作為藍牙音箱，接收手機等裝置的聲音。\n選擇藍牙接收後，在手機等裝置的藍牙設定中查找並連線本頁顯示的藍牙名稱，再從手機播放音訊。音源和播放控制由手機等傳送裝置管理。") \
    X(BT_MODE5_HELP, "向电脑发送蓝牙按键和麦克风语音。\n选择蓝牙键盘与语音，在电脑上配对并选择蓝牙麦克风。打开 HID 测试页和电脑上的空白文本框，点击测试按键；按住 Alt 可测试组合键。实际功能取决于蓝牙模块固件及电脑支持。", "Send Bluetooth keystrokes and microphone audio to a computer.\nSelect Bluetooth keyboard & voice, pair on the computer and select the Bluetooth microphone. Open the HID test page and a blank text field on the computer to test keys and Alt combinations. Availability depends on module firmware and computer support.", "向電腦傳送藍牙按鍵和麥克風語音。\n選擇藍牙鍵盤與語音，在電腦上配對並選擇藍牙麥克風。開啟 HID 測試頁和電腦上的空白文字框，點選測試按鍵；按住 Alt 可測試組合鍵。實際功能取決於藍牙模組韌體及電腦支援。") \
    X(BT_UPGRADE, "蓝牙升级", "Bluetooth upgrade", "藍牙升級") \
    X(BT_UPGRADE_DESC, "升级蓝牙芯片，不自动待机，离开本页即退出", "Upgrade the Bluetooth chip; no auto standby, leaving this page exits", "升級藍牙晶片，不自動待機，離開本頁即退出") \
    X(BT_UPGRADE_TIMEOUT, "升级进度长时间未更新，请在手机上确认", "No progress update. Check your phone.", "升級進度長時間未更新，請在手機上確認") \
    X(BT_UPGRADE_HELP, "用于通过手机等设备升级蓝牙芯片，连接方式与蓝牙接收相同。\n选择蓝牙升级后，在发起升级的设备上连接本页显示的蓝牙名称，再开始升级，设备会显示升级进度并暂时锁定操作。此模式下设备不会自动待机；升级期间请保持电量充足，停留在本页，不要切换模式、复位蓝牙或关机。离开蓝牙设置会中断升级并切回本机音频，请在升级完成后再离开。", "Upgrade the Bluetooth chip from a phone or another device. It connects the same way as Bluetooth receive.\nSelect Bluetooth upgrade, connect to the name shown on this page from the device that runs the upgrade, then start it. The progress dialog temporarily locks the controls. Auto standby is off in this mode. Keep the battery charged, stay on this page, and do not switch modes, reset Bluetooth or power off during the upgrade. Leaving Bluetooth settings interrupts the upgrade and returns to Local audio, so leave only after it finishes.", "用於透過手機等裝置升級藍牙晶片，連線方式與藍牙接收相同。\n選擇藍牙升級後，在發起升級的裝置上連線本頁顯示的藍牙名稱，再開始升級，裝置會顯示升級進度並暫時鎖定操作。此模式下裝置不會自動待機；升級期間請保持電量充足，停留在本頁，不要切換模式、重設藍牙或關機。離開藍牙設定會中斷升級並切回本機音訊，請在升級完成後再離開。") \
    X(BT_MODE1_DESC, "使用本机麦克风和扬声器", "Use the built-in microphone and speaker", "使用本機麥克風和喇叭") \
    X(BT_MODE2_DESC, "连接蓝牙音箱或耳机播放声音", "Play audio through a Bluetooth speaker or headset", "連線藍牙音箱或耳機播放聲音") \
    X(BT_MODE3_DESC, "接收手机等设备播放的声音", "Receive audio played by a phone or other device", "接收手機等裝置播放的聲音") \
    X(BT_MODE5_DESC, "向连接设备发送按键和语音", "Send keystrokes and voice to the connected device", "向連線裝置傳送按鍵和語音") \
    X(BT_NAME_FAILED, "名称查询失败，请重试", "Name query failed; try again", "名稱查詢失敗，請重試") \
    X(BT_MODE1, "本机音频", "Local audio", "本機音訊") \
    X(BT_MODE2, "蓝牙发送", "Bluetooth transmit", "藍牙傳送") \
    X(BT_MODE3, "蓝牙接收", "Bluetooth receive", "藍牙接收") \
    X(BT_MODE5, "蓝牙键盘与语音", "Bluetooth keyboard & voice", "藍牙鍵盤與語音") \
    X(BT_MODE5_SET, "模式5：请在电脑配对并选择蓝牙麦克风", "Mode 5: pair on PC and select Bluetooth mic", "模式5：請在電腦配對並選擇藍牙麥克風") \
    X(BT_SWITCH_MODE5, "切换模式5...", "Switching to mode 5...", "切換模式5...") \
    X(BT_HID_TITLE, "HID 快捷键测试", "HID shortcut test", "HID 快捷鍵測試") \
    X(BT_AUDIO_DEVICES, "蓝牙设备管理", "Bluetooth device manager", "藍牙裝置管理") \
    X(BT_MY_DEVICES, "我的设备", "My devices", "我的裝置") \
    X(BT_NEARBY_DEVICES, "附近设备", "Nearby devices", "附近裝置") \
    X(BT_NEARBY_SCAN_HINT, "未发现附近设备\n请将耳机或音箱置于配对模式", "No nearby devices\nPut the headset or speaker in pairing mode", "未發現附近裝置\n請將耳機或音箱置於配對模式") \
    X(BT_NEARBY_SCANNING_HINT, "正在扫描附近设备…\n请将耳机或音箱置于配对模式", "Scanning nearby devices…\nPut the headset or speaker in pairing mode", "正在掃描附近裝置…\n請將耳機或音箱置於配對模式") \
    X(BT_BUSY, "蓝牙忙，请稍后重试", "Bluetooth busy. Try again.", "藍牙忙碌，請稍後重試") \
    X(BT_LINK_VERSION, "需蓝牙固件 V1.14 或更高版本", "Requires Bluetooth V1.14 or later", "需藍牙韌體 V1.14 或更高版本") \
    X(BT_COMMAND_FAILED, "蓝牙操作失败，请重试", "Bluetooth failed. Try again.", "藍牙操作失敗，請重試") \
    X(BT_FORGET_CONFIRM, "移除记录？已连接时还会断开并清除芯片配对。", "Remove device? If connected, this disconnects and clears chip pairings.", "移除記錄？已連線時還會斷開並清除晶片配對。") \
    X(BT_MY_DEVICES_EMPTY, "暂无已保存设备，连接成功后会显示在这里", "No saved devices yet. Connected devices appear here.", "尚無已儲存裝置，連線成功後會顯示在這裡") \
    X(BT_DEVICES_SAVE_FAILED, "设备记录读写失败，请检查 SD 卡", "Check SD card for device records", "裝置記錄讀寫失敗，請檢查 SD 卡") \
    X(BT_HID_HINT, "先在电脑配对 HID，再打开空白文本框测试。单击按钮发送一次按键，按住 Alt 可测试长按。", "Pair HID on your PC, then test in a blank text field. Click buttons send one keystroke; hold Alt to test a held key.", "先在電腦配對 HID，再開啟空白文字框測試。單擊按鈕傳送一次按鍵，按住 Alt 可測試長按。") \
    X(BT_HID_ENTER, "回车", "Enter", "回車") \
    X(BT_HID_LEFT, "左方向键", "Left", "左方向鍵") \
    X(BT_HID_RIGHT, "右方向键", "Right", "右方向鍵") \
    X(BT_HID_RELEASE, "释放全部", "Release all", "釋放全部") \
    X(BT_HID_HOLD_ALT, "按住 Alt", "Hold Alt", "按住 Alt") \
    X(BT_HID_SPACE, "空格", "Space", "空格") \
    X(BT_HID_TAB, "制表键", "Tab", "製表鍵") \
    X(BT_HID_ESC, "退出键", "Esc", "退出鍵") \
    X(BT_HID_BACKSPACE, "退格", "Backspace", "退格") \
    X(BT_HID_DELETE, "删除", "Delete", "刪除") \
    X(BT_HID_UP, "上方向键", "Up", "上方向鍵") \
    X(BT_HID_DOWN, "下方向键", "Down", "下方向鍵") \
    X(BT_HID_READY, "请在电脑确认按键效果", "Check keystrokes on your PC", "請在電腦確認按鍵效果") \
    X(BT_HID_WAITING, "已发送，等待蓝牙模块响应", "Sent; waiting for Bluetooth response", "已傳送，等待藍牙模組回應") \
    X(BT_HID_SUBMITTED, "已提交按键请求，请在电脑确认效果", "Key request submitted; check the PC", "已提交按鍵請求，請在電腦確認效果") \
    X(BT_HID_INVALID, "快捷键参数错误", "Invalid shortcut parameters", "快捷鍵參數錯誤") \
    X(BT_HID_DISCONNECTED, "HID 未连接，请先在电脑配对并连接", "HID disconnected; pair and connect on PC", "HID 未連線，請先在電腦配對並連線") \
    X(BT_HID_SEND_FAILED, "快捷键发送失败，请重试", "Could not send shortcut; try again", "快捷鍵傳送失敗，請重試") \
    X(BT_HID_NEED_MODE5, "请先切换到模式5", "Switch to mode 5 first", "請先切換到模式5") \
    X(BT_MODE1_SET, "模式1 已设置", "Mode 1 set", "模式1 已設定") \
    X(BT_MODE2_SET, "模式2 已设置，可扫描设备", "Mode 2 set, ready to scan", "模式2 已設定，可掃描裝置") \
    X(BT_MODE3_SET, "模式3 已设置", "Mode 3 set", "模式3 已設定") \
    X(BT_SCANNING, "正在扫描...", "Scanning...", "正在掃描...") \
    X(BT_SCAN_DONE_FMT, "扫描完成，共 %d 个设备", "Scan done, %d device(s)", "掃描完成，共 %d 個裝置") \
    X(BT_CONNECTING, "正在连接...", "Connecting...", "正在連線...") \
    X(BT_CONNECT_OK, "连接成功", "Connected", "連線成功") \
    X(BT_CONNECT_TIMEOUT, "连接失败 (超时)", "Connect failed (timeout)", "連線失敗 (逾時)") \
    X(BT_CALL_MODE_SCO, "通话模式 (SCO 已建立)", "Call mode (SCO up)", "通話模式 (SCO 已建立)") \
    X(BT_MUSIC_MODE_SCO, "音乐模式 (SCO 已断开)", "Music mode (SCO down)", "音樂模式 (SCO 已中斷)") \
    X(BT_SWITCH_MODE1, "切换模式1...", "Switching to mode 1...", "切換模式1...") \
    X(BT_SWITCH_MODE2, "切换模式2...", "Switching to mode 2...", "切換模式2...") \
    X(BT_SWITCH_MODE3, "切换模式3...", "Switching to mode 3...", "切換模式3...") \
    X(BT_UART_NOT_INIT, "UART 未初始化", "UART not initialized", "UART 未初始化") \
    X(BT_PWR_RESET_OK, "蓝牙电源已复位", "BT power reset", "藍牙電源已重設") \
    X(BT_PWR_RESETTING, "正在复位，请稍候...", "Resetting, please wait...", "正在重設，請稍候...") \
    X(BT_PWR_RESET_RECONNECT, "已复位，正在重新连接...", "Reset complete, reconnecting...", "已重設，正在重新連線...") \
    X(BT_PWR_RESET_FAILED, "复位失败，请重试", "Reset failed, please retry", "重設失敗，請重試") \
    X(BT_NEED_MODE2, "请先切换到模式2", "Switch to mode 2 first", "請先切換到模式2") \
    X(BT_SCAN_START, "开始扫描...", "Starting scan...", "開始掃描...") \
    X(SETTINGS_FRONTLIGHT_TITLE, "前光", "Frontlight", "前光") \
    X(SETTINGS_FRONTLIGHT_COOL, "冷光", "Cool", "冷光") \
    X(SETTINGS_FRONTLIGHT_WARM, "暖光", "Warm", "暖光") \
    X(SETTINGS_FRONTLIGHT_BOTH, "双色", "Dual", "雙色") \
    X(SETTINGS_FRONTLIGHT_OFF, "关闭", "Off", "關閉") \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_FMT, "亮度：%d", "Brightness: %d", "亮度：%d") \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_DEC, "-", "-", "-") \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_INC, "+", "+", "+") \
    X(SETTINGS_HARDWARE_INFO, "硬件信息", "Hardware information", "硬體資訊") \
    X(SETTINGS_ABOUT_DEVICE_MODEL, "设备型号", "Device model", "裝置型號") \
    X(SETTINGS_ABOUT_CHIP, "芯片型号", "Chip", "晶片型號") \
    X(SETTINGS_ABOUT_CORES, "CPU 核心", "CPU cores", "CPU 核心") \
    X(SETTINGS_ABOUT_CORES_FMT, "%u 核", "%u cores", "%u 核") \
    X(OTA_CHECK_FAILED, "检测失败，请检查网络后重试", "Check network and retry", "偵測失敗，請檢查網路後重試") \
    X(OTA_CHECK_FAILED_STATUS, "检测失败", "Check failed", "偵測失敗") \
    X(OTA_ALREADY_LATEST, "已是最新版本", "Up to date", "已是最新版本") \
    X(SETTINGS_ABOUT_FW, "固件版本", "Firmware version", "韌體版本") \
    X(SETTINGS_ABOUT_FW_VER_FMT, "v%s", "v%s", "v%s") \
    X(SETTINGS_ABOUT_BUILD, "编译时间", "Build time", "編譯時間") \
    X(SETTINGS_ABOUT_MAC, "MAC 地址", "MAC", "MAC 位址") \
    X(SETTINGS_ABOUT_FLASH, "Flash 容量", "Flash", "Flash 容量") \
    X(SETTINGS_ABOUT_PSRAM, "PSRAM 总大小", "PSRAM", "PSRAM 總大小") \
    X(SETTINGS_ABOUT_NONE, "无", "None", "無") \
    X(SETTINGS_TEST_AUTO, "自动测试", "Auto test", "自動測試") \
    X(SETTINGS_TEST_TOUCH, "触摸测试", "Touch test", "觸控測試") \
    X(SETTINGS_TEST_BATTERY, "电池测试", "Battery test", "電池測試") \
    X(SETTINGS_TEST_AGING, "老化测试", "Aging test", "老化測試") \
    X(SETTINGS_TEST_OK, "正常", "OK", "正常") \
    X(SETTINGS_TEST_FAIL, "失败", "Failed", "失敗") \
    X(SETTINGS_TEST_NOT_DETECTED, "未检测到", "Not found", "未偵測到") \
    X(SETTINGS_TEST_READ_FAIL, "读取失败", "Read failed", "讀取失敗") \
    X(SETTINGS_TEST_SDCARD, "SD卡", "SD card", "SD卡") \
    X(SETTINGS_TEST_SD_MOUNT_FAIL, "未插卡/挂载失败", "No card / mount fail", "未插卡/掛載失敗") \
    X(SETTINGS_TEST_AUDIO_TITLE, "音频", "Audio", "音訊") \
    X(SETTINGS_TEST_AUDIO_HOLD, "按住说话", "Hold to talk", "按住說話") \
    X(SETTINGS_TEST_AUDIO_RECORDING, "录音中…", "Recording…", "錄音中…") \
    X(SETTINGS_TEST_AUDIO_CONFIRM, "录音、喇叭是否正常？", "Mic and speaker OK?", "錄音、喇叭是否正常？") \
    X(SETTINGS_TEST_YES, "是", "Yes", "是") \
    X(SETTINGS_TEST_NO, "否", "No", "否") \
    X(RECORD_PLAYING, "播放中…", "Playing…", "播放中…") \
    X(SETTINGS_TEST_CAMERA, "摄像头", "Camera", "相機") \
    X(SETTINGS_TEST_BACK, "返回", "Back", "返回") \
    X(SETTINGS_TEST_BATTERY_GAUGE, "电量计", "Fuel gauge", "電量計") \
    X(SETTINGS_TEST_BATTERY_MODE, "计算方式", "Method", "計算方式") \
    X(SETTINGS_TEST_BATTERY_CHIP, "芯片 SOC", "Chip SOC", "晶片 SOC") \
    X(SETTINGS_TEST_BATTERY_CURVE, "电压换算", "Voltage", "電壓換算") \
    X(SETTINGS_TEST_BATTERY_DESIGN, "设计容量", "Design", "設計容量") \
    X(SETTINGS_TEST_BATTERY_FCC, "满充容量", "FCC", "滿充容量") \
    X(SETTINGS_TEST_BATTERY_RM, "剩余容量", "Remaining", "剩餘容量") \
    X(SETTINGS_TEST_BATTERY_SOC, "显示电量", "Shown SOC", "顯示電量") \
    X(SETTINGS_TEST_BATTERY_SOC_RAW, "电量(瞬时)", "SOC (instant)", "電量(瞬時)") \
    X(SETTINGS_TEST_BATTERY_VOLT, "电压", "Voltage", "電壓") \
    X(SETTINGS_TEST_BATTERY_VOLT_RANGE, "电压波动", "Voltage swing", "電壓波動") \
    X(SETTINGS_TEST_BATTERY_CURR, "电流", "Current", "電流") \
    X(SETTINGS_TEST_BATTERY_GAUGE_STAT, "表计状态", "Gauge state", "表計狀態") \
    X(SETTINGS_TEST_BATTERY_CHARGING, "充电中", "Charging", "充電中") \
    X(SETTINGS_TEST_BATTERY_FULL, "已充满", "Full", "已充滿") \
    X(SETTINGS_TEST_BATTERY_DISCHARGING, "放电中", "Discharging", "放電中") \
    X(SETTINGS_TEST_BATTERY_IDLE_LOAD, "空载", "Idle", "空載") \
    X(SETTINGS_TEST_BATTERY_VBUS, "VBUS", "VBUS", "VBUS") \
    X(SETTINGS_TEST_BATTERY_CHIP_CHG, "芯片充电", "Chip charge", "晶片充電") \
    X(SETTINGS_TEST_BATTERY_CHG_EN, "充电使能", "Charge enable", "充電使能") \
    X(SETTINGS_TEST_BATTERY_ICHG, "设定电流", "Charge current", "設定電流") \
    X(SETTINGS_TEST_BATTERY_VREG, "截止电压", "Charge voltage", "截止電壓") \
    X(SETTINGS_TEST_BATTERY_MATCH, "一致性", "Consistency", "一致性") \
    X(SETTINGS_TEST_BATTERY_CHG_NOT, "未充电/已满", "Not charging / full", "未充電/已滿") \
    X(SETTINGS_TEST_BATTERY_CHG_CC, "涓流/预充/CC", "Trickle/pre/CC", "涓流/預充/CC") \
    X(SETTINGS_TEST_BATTERY_CHG_CV, "恒压降流", "CV taper", "恆壓降流") \
    X(SETTINGS_TEST_BATTERY_CHG_TOPOFF, "Top-off", "Top-off", "Top-off") \
    X(SETTINGS_TEST_BATTERY_EN_ON, "开", "On", "開") \
    X(SETTINGS_TEST_BATTERY_EN_OFF, "关", "Off", "關") \
    X(SETTINGS_TEST_BATTERY_VBUS_NONE, "无输入", "No input", "無輸入") \
    X(SETTINGS_TEST_BATTERY_VBUS_SDP, "USB SDP", "USB SDP", "USB SDP") \
    X(SETTINGS_TEST_BATTERY_VBUS_CDP, "USB CDP", "USB CDP", "USB CDP") \
    X(SETTINGS_TEST_BATTERY_VBUS_DCP, "USB DCP", "USB DCP", "USB DCP") \
    X(SETTINGS_TEST_BATTERY_VBUS_UNK_ADP, "未知适配器", "Unknown adapter", "未知介面卡") \
    X(SETTINGS_TEST_BATTERY_VBUS_NONSTD, "非标适配器", "Non-std adapter", "非標介面卡") \
    X(SETTINGS_TEST_BATTERY_VBUS_OTG, "OTG", "OTG", "OTG") \
    X(SETTINGS_TEST_BATTERY_VBUS_ADP, "适配器", "Adapter", "介面卡") \
    X(SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN, "有输入(未识别)", "Input (unknown)", "有輸入(未識別)") \
    X(SETTINGS_TEST_BATTERY_MATCH_OK, "一致", "Match", "一致") \
    X(SETTINGS_TEST_BATTERY_MATCH_DPDM, "一致(DPDM关)", "Match (DPDM off)", "一致(DPDM關)") \
    X(SETTINGS_TEST_BATTERY_MISMATCH_CHIP, "芯片在充/表计否", "Chip chg / gauge no", "晶片在充/表計否") \
    X(SETTINGS_TEST_BATTERY_MISMATCH_GAUGE, "表计在充/芯片否", "Gauge chg / chip no", "表計在充/晶片否") \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG, "有输入未在充", "Input, not charging", "有輸入未在充") \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_IN, "无输入却在充?", "No input but charging?", "無輸入卻在充?") \
    X(SETTINGS_TEST_AGING_NO_WALLPAPER, "暂无壁纸", "No wallpaper", "尚無桌布") \
    X(SETTINGS_TEST_AGING_SD_FILE_READ, "壁纸文件读取失败，请检查 SD 卡", "Cannot read wallpaper file. Check SD card.", "桌布檔案讀取失敗，請檢查 SD 卡") \
    X(SETTINGS_TEST_AGING_SD_IMAGE_INVALID, "壁纸损坏或不完整，请更换图片", "Image damaged or incomplete. Replace wallpaper.", "桌布損壞或不完整，請更換圖片") \
    X(SETTINGS_TEST_AGING_SD_IMAGE_UNSUPPORTED, "壁纸格式或尺寸不支持，请更换图片", "Format or size unsupported. Replace wallpaper.", "桌布格式或尺寸不支援，請更換圖片") \
    X(SETTINGS_TEST_AGING_SD_DECODE, "壁纸解码失败，请更换图片后重试", "Cannot decode wallpaper. Replace image, retry.", "桌布解碼失敗，請更換圖片後重試") \
    X(SETTINGS_TEST_AGING_SD_MEMORY, "壁纸解码内存不足，稍后重试", "Not enough memory to decode. Retrying.", "桌布解碼記憶體不足，稍後重試") \
    X(SETTINGS_TEST_AGING_SD_TASK, "壁纸读取任务创建失败，稍后重试", "Cannot start wallpaper read task. Retrying.", "桌布讀取任務建立失敗，稍後重試") \
    X(SETTINGS_TEST_AGING_RESTART_COUNT_FMT, "重启次数：%d", "Restarts: %d", "重新啟動次數：%d") \
    X(SETTINGS_TEST_AGING_SAVE_FAILED, "老化状态保存失败，正在重试", "Cannot save aging state. Retrying.", "老化狀態儲存失敗，正在重試") \
    X(SETTINGS_TEST_AGING_RUNNING, "老化测试中（震动循环）", "Aging in progress", "老化測試中（震動迴圈）") \
    X(STANDBY, "待命", "Standby", "待命") \
    X(CONNECTING, "连接中...", "Connecting...", "連線中...") \
    X(LISTENING, "聆听中...", "Listening...", "聆聽中...") \
    X(ASSISTANT_THINKING, "思考中...", "Thinking...", "思考中...") \
    X(SPEAKING, "回答中...", "Speaking...", "回答中...") \
    X(PLEASE_WAIT, "请稍候...", "Please wait...", "請稍候...") \
    X(LOADING_PROTOCOL, "登录服务...", "Logging in...", "登入服務...") \
    X(VOICE_STARTING_NET, "正在联网启动，完成后自动开始", "Connecting; will start automatically", "正在連線啟動，完成後自動開始") \
    X(SERVER_NOT_CONNECTED, "无法连接服务，请稍后再试", "Unable to connect to service", "無法連線服務，請稍後再試") \
    X(WIFI_CONFIG_MODE, "配网模式", "Wi-Fi Setup", "配網模式") \
    X(NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網") \
    X(VERSION, "版本 ", "Ver ", "版本 ") \
    X(ERROR, "错误", "Error", "錯誤") \
    X(CHECKING_NEW_VERSION, "检查新版本...", "Checking...", "檢查新版本...") \
    X(ACTIVATION, "激活设备", "Activation", "啟用裝置") \
    X(ACTIVATION_CODE_FMT, "验证码:%s", "Code:%s", "驗證碼:%s") \
    X(OTA_UPGRADE, "OTA 升级", "OTA Upgrade", "OTA 升級") \
    X(UPGRADING, "正在升级系统...", "System is upgrading...", "正在升級系統...") \
    X(UPGRADE_FAILED, "升级失败", "Upgrade failed", "升級失敗") \
    X(OTA_SUCCESS_REBOOT, "升级成功，即将重启", "Upgrade OK, rebooting", "升級成功，即將重新啟動") \
    X(OTA_MANUAL, "手动升级", "Manual upgrade", "手動升級") \
    X(SERVER_ERROR, "服务错误", "Server error", "服務錯誤") \
    X(SERVER_TIMEOUT, "服务超时", "Server timeout", "服務逾時") \
    X(OTA_TITLE, "系统升级", "System upgrade", "系統升級") \
    X(OTA_CUR_VER_FMT, "当前版本: %s", "Current: %s", "目前版本: %s") \
    X(OTA_NEW_VER_FMT, "新版本: %s", "New: %s", "新版本: %s") \
    X(OTA_HINT, "升级过程请勿断电", "Do not power off during upgrade", "升級過程請勿斷電") \
    X(OTA_CONFIRM_FMT, "发现新版本 %s\n是否升级？", "New version %s\nUpgrade?", "發現新版本 %s\n是否升級？") \
    X(OTA_SD_CONFIRM_FMT, "SD 固件升级\n当前 %s\n是否升级？", "SD firmware\nCurrent %s\nUpgrade?", "SD 韌體升級\n目前 %s\n是否升級？") \
    X(BT_OTA_TITLE, "蓝牙固件", "Bluetooth firmware", "藍牙韌體") \
    X(BT_OTA_VERSION_UNKNOWN, "无法读取蓝牙固件版本", "Cannot read Bluetooth firmware version", "無法讀取藍牙韌體版本") \
    X(BT_OTA_VERSION_TOO_LOW, "蓝牙固件需为 1.12 或更高版本才支持升级", "Bluetooth firmware must be 1.12 or later to update", "藍牙韌體需為 1.12 或更高版本才支援升級") \
    X(BT_OTA_CHECK_FAILED, "获取蓝牙固件信息失败", "Failed to check Bluetooth firmware", "取得藍牙韌體資訊失敗") \
    X(BT_OTA_NO_FIRMWARE, "暂无适用的蓝牙固件", "No compatible Bluetooth firmware", "尚無適用的藍牙韌體") \
    X(BT_OTA_INFO_INVALID, "蓝牙固件信息异常", "Invalid Bluetooth firmware information", "藍牙韌體資訊異常") \
    X(BT_OTA_DOWNLOADING, "正在下载蓝牙固件", "Downloading Bluetooth firmware", "正在下載藍牙韌體") \
    X(BT_OTA_DOWNLOAD_FAILED, "蓝牙固件下载失败", "Bluetooth firmware download failed", "藍牙韌體下載失敗") \
    X(BT_OTA_SD_CONFIRM_FMT, "SD 卡发现蓝牙固件\n当前 %s\n是否升级？", "Bluetooth firmware on SD\nCurrent %s\nUpgrade?", "SD 卡發現藍牙韌體\n目前 %s\n是否升級？") \
    X(BT_OTA_FILE_MISSING, "未找到蓝牙升级包", "Bluetooth firmware not found", "未找到藍牙升級包") \
    X(BT_OTA_FILE_INVALID, "蓝牙芯片固件文件无效", "Invalid Bluetooth firmware file", "藍牙晶片韌體檔案無效") \
    X(OTA_UPGRADE_NOW, "立即升级", "Upgrade now", "立即升級") \
    X(OTA_IGNORE_VERSION, "忽略此版本", "Ignore version", "忽略此版本") \
    X(OTA_REMIND_LATER, "稍后提醒", "Remind later", "稍後提醒") \
    X(COMMON_SERVICE_UNCONFIGURED, "尚未配置云服务", "Cloud service not configured", "尚未設定雲端服務") \
    X(COMMON_CANCEL, "取消", "Cancel", "取消") \
    X(COMMON_REMOVE, "删除", "Delete", "刪除") \
    X(COMMON_SELECT_ALL, "全选", "Select all", "全選") \
    X(TASK_API_ERROR, "接口返回错误", "API error", "介面返回錯誤") \
    X(TASK_BATCH_COMPLETING, "批量完成中...", "Batch completing...", "批次完成中...") \
    X(TASK_BATCH_FAIL, "批量操作失败", "Batch failed", "批次操作失敗") \
    X(TASK_BATCH_REMOVING, "批量删除中...", "Deleting selected items...", "批次刪除中...") \
    X(TASK_BATCH_RESULT_FMT, "成功 %d，失败 %d", "%d ok, %d failed", "成功 %d，失敗 %d") \
    X(TASK_BATCH_START_FAIL, "批量任务启动失败", "Failed to start batch", "批次任務啟動失敗") \
    X(TASK_CHOOSE_ACTION, "选择操作", "Choose action", "選擇操作") \
    X(TASK_COMPLETE, "完成", "Done", "完成") \
    X(TASK_COMPLETED_N_FMT, "已完成 %d 项", "Completed %d", "已完成 %d 項") \
    X(TASK_COMPLETE_FAIL, "完成失败", "Complete failed", "完成失敗") \
    X(TASK_COMPLETE_START_FAIL, "完成任务启动失败", "Failed to start complete", "完成任務啟動失敗") \
    X(TASK_COMPLETE_TODO, "完成待办", "Complete", "完成待辦") \
    X(TASK_COMPLETING, "完成中...", "Completing...", "完成中...") \
    X(TASK_CONNECTING_NET, "正在联网…", "Connecting…", "正在連線…") \
    X(TASK_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗") \
    X(TASK_DATA_FORMAT_ERR, "数据格式错误", "Bad data format", "資料格式錯誤") \
    X(TASK_DELETED, "已删除", "Deleted", "已刪除") \
    X(TASK_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗") \
    X(TASK_DELETE_START_FAIL, "删除任务启动失败", "Failed to start delete", "刪除任務啟動失敗") \
    X(TASK_DELETE_TODO, "删除待办", "Delete", "刪除待辦") \
    X(TASK_DELETING, "删除中...", "Deleting...", "刪除中...") \
    X(TASK_DONE_OK, "任务已完成", "Task completed", "任務已完成") \
    X(TASK_EMPTY_DONE, "暂无已完成任务", "No completed tasks", "尚無已完成任務") \
    X(TASK_EMPTY_TODO, "暂无待办", "No todos", "尚無待辦") \
    X(TASK_INVALID, "无效待办", "Invalid todo", "無效待辦") \
    X(TASK_LOAD_FAIL, "加载失败", "Load failed", "載入失敗") \
    X(TASK_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網") \
    X(TASK_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒") \
    X(TASK_NO_COMPLETABLE, "没有可完成的待办", "Nothing to complete", "沒有可完成的待辦") \
    X(TASK_NO_NETWORK, "无网络", "No network", "無網路") \
    X(TASK_PARSE_FAIL, "响应解析失败", "Response parse failed", "回應解析失敗") \
    X(TASK_PLEASE_WAIT, "请稍候...", "Please wait...", "請稍候...") \
    X(TASK_REFRESH, "刷新", "Refresh", "重新整理") \
    X(TASK_REFRESHED, "已刷新", "Refreshed", "已重新整理") \
    X(TASK_REFRESHING, "刷新中...", "Refreshing...", "重新整理中...") \
    X(TASK_REFRESH_START_FAIL, "刷新启动失败", "Failed to start refresh", "啟動重新整理失敗") \
    X(TASK_REMOVED_N_FMT, "已删除 %d 项", "Deleted %d", "已刪除 %d 項") \
    X(TASK_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗") \
    X(TASK_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d") \
    X(TASK_SELECT_FIRST, "请先选择", "Select items first", "請先選擇") \
    X(TASK_TAB_DONE, "已完成", "Done", "已完成") \
    X(TASK_TAB_TODO, "待办", "Todo", "待辦") \
    X(TASK_TITLE_DONE, "已完成", "Done", "已完成") \
    X(TASK_TITLE_TODO, "待办事项", "Schedule", "待辦事項") \
    X(TASK_SECTION_EVENTS, "今日行程", "Today's events", "今日行程") \
    X(TASK_EVENT_ALL_DAY, "全天", "All day", "全天") \
    X(TASK_EVENT_READONLY, "行程仅供查看", "Events are view-only", "行程僅供檢視") \
    X(TASK_EVENT_CALENDAR_FMT, "日历：%s", "Calendar: %s", "日曆：%s") \
    X(TASK_STALE_HINT, "显示上次同步数据", "Showing last synced data", "顯示上次同步資料") \
    X(CONNECTED_TO, "已连接 ", "Connected ", "已連線 ") \
    X(SETTINGS_NET_WIFI_CFG_HINT, "扫描附近 WiFi，选择后输入密码", "Scan nearby Wi-Fi and enter the password", "掃描附近 WiFi，選擇後輸入密碼") \
    X(NETWORK_TITLE, "配置 WIFI", "Configure Wi-Fi", "設定 WIFI") \
    X(NETWORK_TAB_NEARBY, "附近", "Nearby", "附近") \
    X(NETWORK_TAB_SAVED, "已保存", "Saved", "已儲存") \
    X(NETWORK_SCAN, "刷新", "Refresh", "重新整理") \
    X(NETWORK_SCANNING, "正在扫描附近 WiFi…", "Scanning nearby Wi-Fi…", "正在掃描附近 WiFi…") \
    X(NETWORK_WIFI_INIT, "正在初始化 WiFi…", "Initializing Wi-Fi…", "正在初始化 WiFi…") \
    X(NETWORK_WIFI_INIT_FAIL, "WiFi 初始化失败", "Wi-Fi init failed", "WiFi 初始化失敗") \
    X(NETWORK_SCAN_FAIL, "启动扫描失败", "Failed to start scan", "啟動掃描失敗") \
    X(NETWORK_SCAN_TIMEOUT, "扫描超时", "Scan timed out", "掃描逾時") \
    X(NETWORK_SCAN_DONE_FMT, "扫描完成，共 %d 个网络", "Scan done, %d networks", "掃描完成，共 %d 個網路") \
    X(NETWORK_SCAN_TASK_FAIL, "无法启动扫描任务", "Cannot start scan task", "無法啟動掃描任務") \
    X(NETWORK_NEARBY_EMPTY, "未发现网络，点「刷新」重试", "No networks. Tap Refresh to retry", "未發現網路，點「重新整理」重試") \
    X(NETWORK_SAVED_EMPTY, "暂无已保存的 WiFi", "No saved Wi-Fi yet", "尚無已儲存的 WiFi") \
    X(NETWORK_AUTH_OPEN, "[开放]", "[Open]", "[開放]") \
    X(NETWORK_AUTH_SECURE, "[加密]", "[Secured]", "[加密]") \
    X(NETWORK_CONNECT_TO_FMT, "连接到：%s", "Connect to: %s", "連線到：%s") \
    X(NETWORK_PWD_HINT, "请输入 WiFi 密码（8~63 字符）", "Enter Wi-Fi password (8–63 chars)", "請輸入 WiFi 密碼（8~63 字元）") \
    X(NETWORK_CANCEL, "取消", "Cancel", "取消") \
    X(NETWORK_CONNECTING_FMT, "正在连接 %s …", "Connecting to %s …", "正在連線 %s …") \
    X(NETWORK_CONNECTED_FMT, "已连接 %s", "Connected to %s", "已連線 %s") \
    X(NETWORK_CONNECT_FAIL, "连接失败", "Connection failed", "連線失敗") \
    X(NETWORK_CONNECT_FAIL_REFRESH, "请重新刷新 WiFi 列表", "Please refresh the Wi-Fi list", "請重新重新整理 WiFi 清單") \
    X(COMMON_CONNECT_TIMEOUT, "连接超时", "Connection timed out", "連線逾時") \
    X(NETWORK_CONNECT_TIMEOUT_HINT, "未能在 15 秒内完成连接，请重试", "Could not connect within 15s; retry", "未能在 15 秒內完成連線，請重試") \
    X(NETWORK_CONNECT_TASK_FAIL, "无法启动连接任务", "Cannot start connect task", "無法啟動連線任務") \
    X(NETWORK_SSID_INVALID, "SSID 不合法", "Invalid SSID", "SSID 不合法") \
    X(NETWORK_PWD_TOO_LONG, "密码超长", "Password too long", "密碼超長") \
    X(NETWORK_ERR_BAD_PASSWORD, "密码错误，请重新输入", "Wrong password; try again", "密碼錯誤，請重新輸入") \
    X(NETWORK_ERR_AP_GONE, "未找到该 WiFi（信号丢失）", "Wi-Fi not found (signal lost)", "未找到該 WiFi（訊號丟失）") \
    X(NETWORK_ERR_ASSOC, "关联失败，路由器拒绝连接", "Association failed; AP rejected", "關聯失敗，路由器拒絕連線") \
    X(NETWORK_ERR_WEAK, "信号太弱，连接超时", "Signal too weak; timed out", "訊號太弱，連線逾時") \
    X(NETWORK_ERR_REASON_FMT, "连接被拒绝 (reason=%u)", "Rejected (reason=%u)", "連線被拒絕 (reason=%u)") \
    X(NETWORK_DEFAULT_FMT, "%s（默认）", "%s (default)", "%s（預設）") \
    X(NETWORK_SET_DEFAULT, "置顶", "Default", "置頂") \
    X(NETWORK_DELETE, "删除", "Delete", "刪除") \
    X(NETWORK_CLEAR_ALL, "清空", "Clear", "清空") \
    X(NETWORK_FORGET_CONFIRM, "确认忘记此网络？", "Forget this network?", "確認忘記此網路？") \
    X(NETWORK_CLEAR_ALL_CONFIRM, "确认清空所有已保存的网络？", "Forget all saved networks?", "確認清空所有已儲存的網路？") \
    X(NETWORK_BUSY_RETRY, "网络操作进行中，请稍后重试", "Network busy. Try again shortly.", "網路操作進行中，請稍後重試") \
    X(NETWORK_SET_DEFAULT_OK, "已设为默认网络", "Set as default network", "已設為預設網路") \
    X(NETWORK_DELETED_OK, "已删除该网络", "Network deleted", "已刪除該網路") \
    X(NETWORK_CLEARED_OK, "已清空已保存网络", "Cleared saved networks", "已清空已儲存網路") \
    X(WIFI_STATUS_SCANNING, "WiFi扫描中", "WiFi scanning", "WiFi掃描中") \
    X(WIFI_STATUS_CONNECTING, "WiFi连接中", "WiFi connecting", "WiFi連線中") \
    X(VOLUME, "音量 ", "Volume ", "音量 ") \
    X(BOOK_ANTIALIAS, "抗锯齿", "Anti-aliasing", "抗鋸齒") \
    X(BOOK_BAD_ARG, "参数错误", "Invalid argument", "參數錯誤") \
    X(BOOK_BLANK, "（空白）", "(Blank)", "（空白）") \
    X(BOOK_BODY, "正文", "Body", "正文") \
    X(BOOK_CANCELLED, "已取消", "Cancelled", "已取消") \
    X(BOOK_CHAPTER_FMT, "第%d章", "Ch.%d", "第%d章") \
    X(BOOK_CHAPTER_NO_TEXT, "（本章无文本）", "(No text in chapter)", "（本章無文字）") \
    X(BOOK_CHAPTER_PROGRESS, "底栏信息", "Footer info", "底欄資訊") \
    X(BOOK_CHECKSUM_FAIL, "校验失败", "Checksum failed", "驗證失敗") \
    X(BOOK_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗") \
    X(BOOK_CONTINUE, "继续阅读", "Continue", "繼續閱讀") \
    X(BOOK_COUNT_FMT, "%d本", "%d", "%d本") \
    X(BOOK_DELETE_FAILED, "删除失败", "Delete failed", "刪除失敗") \
    X(BOOK_DOWNLOAD_FAIL, "下载失败", "Download failed", "下載失敗") \
    X(BOOK_EMPTY_FILE, "空文件", "Empty file", "空檔案") \
    X(BOOK_FINISHED, "已看完", "Finished", "已看完") \
    X(BOOK_FONT_EMPTY, "无可用字体", "No fonts", "無可用字型") \
    X(BOOK_FONT_NAME_INVALID, "文件名无效", "Invalid filename", "檔名無效") \
    X(BOOK_FONT_TITLE, "字体", "Font", "字型") \
    X(BOOK_AUDIOBOOK, "听书", "Listen", "有聲書") \
    X(BOOK_AUDIOBOOK_TOGGLE, "听书开关", "Narration", "有聲書開關") \
    X(BOOK_AUDIOBOOK_SPEED, "语速调节", "Speed", "語速調整") \
    X(BOOK_AUDIOBOOK_VOICE, "音色切换", "Voice", "音色切換") \
    X(BOOK_AUDIOBOOK_TIMER, "定时", "Timer", "定時") \
    X(DURATION_PICKER_HOURS, "小时", "hours", "小時") \
    X(DURATION_PICKER_MINUTES, "分钟", "minutes", "分鐘") \
    X(BOOK_AUDIOBOOK_SELECT_VOICE, "选择音色", "Choose voice", "選擇音色") \
    X(BOOK_AUDIOBOOK_VOICE_COUNT_FMT, "共 %u 种", "%u voices", "共 %u 種") \
    X(BOOK_AUDIOBOOK_PREVIEW, "试听", "Preview", "試聽") \
    X(BOOK_AUDIOBOOK_PREVIEW_FAIL, "试听失败", "Preview failed", "試聽失敗") \
    X(BOOK_AUDIOBOOK_COMIC_UNSUPPORTED, "漫画暂不支持听书", "Comics do not support narration.", "漫畫暫不支援聽書") \
    X(BOOK_AUDIOBOOK_UNAVAILABLE, "听书服务未配置", "Narration service not configured", "有聲書服務未設定") \
    X(BOOK_FOOTER_BATTERY, "电量", "Battery", "電量") \
    X(BOOK_FOOTER_PROGRESS, "进度", "Progress", "進度") \
    X(COMMON_TIME, "时间", "Time", "時間") \
    X(BOOK_FOOTER_TITLE, "章节名", "Chapter", "章節名") \
    X(BOOK_LINE_GAP, "行距", "Line spacing", "行距") \
    X(BOOK_MARGIN_TOP, "上", "Top", "上") \
    X(BOOK_MARGIN_BOTTOM, "下", "Bottom", "下") \
    X(BOOK_MARGIN_LEFT, "左", "Left", "左") \
    X(BOOK_MARGIN_RIGHT, "右", "Right", "右") \
    X(BOOK_MARGIN, "边距", "Margin", "邊距") \
    X(BOOK_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒") \
    X(BOOK_NO_CONTINUE, "暂无可续", "Nothing to continue", "尚無可續") \
    X(BOOK_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL", "缺少下載位址") \
    X(BOOK_NO_NETWORK, "无网络", "No network", "無網路") \
    X(BOOK_NO_RECENT, "暂无最近阅读", "No recent books", "尚無最近閱讀") \
    X(BOOK_NO_SD, "未检测到 SD 卡\n请插入后重试", "No SD card\nInsert and retry", "未偵測到 SD 卡\n請插入後重試") \
    X(BOOK_NO_SD_SHORT, "未检测到 SD 卡", "No SD card", "未偵測到 SD 卡") \
    X(BOOK_OPEN_FAILED, "打开失败", "Open failed", "開啟失敗") \
    X(BOOK_OPEN_FAILED_IO, "打开失败\n文件不存在或 SD 读取失败", "Open failed\nFile missing or SD read failed", "開啟失敗\n檔案不存在或 SD 讀取失敗") \
    X(BOOK_OPEN_FAILED_DATA, "打开失败\n书籍损坏或正文格式无效", "Open failed\nDamaged book or invalid content", "開啟失敗\n書籍損壞或正文格式無效") \
    X(BOOK_OPEN_FAILED_MEMORY, "打开失败\n可用内存不足", "Open failed\nNot enough memory", "開啟失敗\n可用記憶體不足") \
    X(BOOK_OPEN_FAILED_CACHE, "打开失败\n无法创建或读取阅读缓存，请检查存储卡和剩余空间", "Open failed\nCannot create or read the cache. Check the SD card and free space", "開啟失敗\n無法建立或讀取閱讀快取，請檢查儲存卡和剩餘空間") \
    X(BOOK_OPEN_FAILED_UNSUPPORTED, "打开失败\n暂不支持此书籍格式或文件参数", "Open failed\nUnsupported book format or file parameters", "開啟失敗\n暫不支援此書籍格式或檔案參數") \
    X(BOOK_OPEN_CANCELLED, "已取消打开", "Opening cancelled", "已取消開啟") \
    X(BOOK_OPEN_FAILED_TASK, "打开失败\n无法启动解析任务", "Open failed\nCannot start parse task", "開啟失敗\n無法啟動解析任務") \
    X(BOOK_OPENING, "正在打开", "Opening", "正在開啟") \
    X(STORAGE_MOUNT_FAILED, "SD 卡初始化或挂载失败，请重试", "Cannot initialize or mount SD card. Retry.", "SD 卡初始化或掛載失敗，請重試") \
    X(STORAGE_NOT_READY, "SD 卡未就绪，请检查后重试", "SD card not ready. Check it and retry.", "SD 卡未就緒，請檢查後重試") \
    X(STORAGE_BUSY, "存储暂不可用，请稍后重试", "Storage is busy. Try again shortly.", "儲存暫不可用，請稍後重試") \
    X(STORAGE_USB_OWNED, "SD 卡正由 USB 使用，请先退出传输", "SD card is in use by USB. Stop transfer first.", "SD 卡正由 USB 使用，請先退出傳輸") \
    X(STORAGE_TIMEOUT, "存储响应超时，请检查后重试", "Storage timed out. Check it and retry.", "儲存反應逾時，請檢查後重試") \
    X(STORAGE_NOT_FOUND, "文件或目录不存在，请刷新后重试", "File or folder not found. Refresh and retry.", "檔案或目錄不存在，請重新整理後重試") \
    X(STORAGE_ACCESS_DENIED, "无法访问文件或目录，请检查权限", "Access denied. Check file or folder permissions.", "無法訪問檔案或目錄，請檢查許可權") \
    X(STORAGE_FULL, "存储空间不足，请清理后重试", "Storage is full. Free some space and retry.", "儲存空間不足，請清理後重試") \
    X(STORAGE_READ_ONLY, "存储为只读，无法保存更改", "Storage is read-only. Changes cannot be saved.", "儲存為只讀，無法儲存更改") \
    X(STORAGE_MEMORY, "存储操作内存不足，请稍后重试", "Not enough memory. Try again shortly.", "儲存操作記憶體不足，請稍後重試") \
    X(STORAGE_CONFLICT, "目标文件已存在，请刷新后重试", "Target file already exists. Refresh and retry.", "目標檔案已存在，請重新整理後重試") \
    X(BOOK_FOLDER, "文件夹", "Folder", "資料夾") \
    X(BOOK_LOADING, "加载中...", "Loading...", "載入中...") \
    X(BOOK_ORIENT_LAND_LEFT, "左横", "Left", "左橫") \
    X(BOOK_ORIENT_LAND_RIGHT, "右横", "Right", "右橫") \
    X(BOOK_ORIENT_PORTRAIT, "竖屏", "Port.", "直向") \
    X(BOOK_OUT_OF_MEMORY, "内存不足", "Out of memory", "記憶體不足") \
    X(BOOK_PAGE_LOAD_FAILED, "无法加载页面", "Cannot load page", "無法載入頁面") \
    X(BOOK_PAGE_UNSUPPORTED, "此页格式不支持，请经 Drive 转换后再读", "Unsupported page format. Convert via Drive first.", "此頁格式不支援，請經 Drive 轉換後再讀") \
    X(BOOK_PAGE_DIRECTION, "翻页方向", "Page direction", "翻頁方向") \
    X(BOOK_GUIDED_VIEW, "分段放大", "Guided view", "分段放大") \
    X(BOOK_TRIM_WHITE, "去白边", "Trim margins", "去白邊") \
    X(BOOK_CONTRAST, "对比", "Contrast", "對比") \
    X(BOOK_CONTRAST_ORIGINAL, "原图", "Original", "原圖") \
    X(BOOK_CONTRAST_DEEPEN, "加深", "Deeper", "加深") \
    X(BOOK_CONTRAST_LIGHTEN, "加淡", "Lighter", "加淡") \
    X(BOOK_FONT_COMPLETE_HINT, "补全字体请查看官方说明", "Complete the font. See the official instructions.", "補齊字型請查看官方說明") \
    X(BOOK_FONT_HINT_VIEW, "查看", "View", "查看") \
    X(BOOK_FONT_HELP_TITLE, "补全官方字体", "Complete the official font", "補齊官方字型") \
    X(BOOK_FONT_HELP_INTRO, "缺字时，将 .ef 阅读字体或 extended-fonts.fontpack 大字库放入 /metalio/e-ink/fonts/。可用 USB 或 AP 传输。扫描下方二维码直接下载字库补丁：", "When characters are missing, put a .ef reading font or extended-fonts.fontpack in /metalio/e-ink/fonts/. Use USB or AP transfer. Scan the QR code below to download the font pack directly:", "缺字時，將 .ef 閱讀字型或 extended-fonts.fontpack 擴展字庫放入 /metalio/e-ink/fonts/。可用 USB 或 AP 傳輸。掃描下方 QR Code 直接下載字庫補丁：") \
    X(BOOK_FONT_HELP_USB, "USB 传输", "USB transfer", "USB 傳輸") \
    X(BOOK_FONT_HELP_USB_1_TITLE, "1. 连接电脑", "1. Connect the computer", "1. 連接電腦") \
    X(BOOK_FONT_HELP_USB_1, "开机后停在主页。用支持数据传输的 USB 线连接设备和电脑，并保持电脑解锁。", "Stay on Home after power-on. Connect the device to the computer with a data USB cable and keep the computer unlocked.", "開機後停在首頁。用支援資料傳輸的 USB 線連接裝置和電腦，並保持電腦解鎖。") \
    X(BOOK_FONT_HELP_USB_2_TITLE, "2. 启用模拟 U 盘", "2. Enable the USB disk", "2. 啟用模擬隨身碟") \
    X(BOOK_FONT_HELP_USB_2, "在主页点击「传输」，选择 USB 传输，在「方式一」启用模拟 U 盘。按钮显示「停用模拟 U 盘」后，电脑即可访问设备磁盘。", "On Home, open Transfer, choose USB, and enable the USB disk under method one. When the button says disable, the computer can open the device disk.", "在首頁點按「傳輸」，選擇 USB 傳輸，在「方式一」啟用模擬隨身碟。按鈕顯示「停用模擬隨身碟」後，電腦即可存取裝置磁碟。") \
    X(BOOK_FONT_HELP_USB_3_TITLE, "3. 复制字体", "3. Copy the font", "3. 複製字型") \
    X(BOOK_FONT_HELP_USB_3, "在电脑上打开设备磁盘，进入 metalio/e-ink/fonts/，复制 .ef 阅读字体或 extended-fonts.fontpack。", "Open the device disk on the computer, go to metalio/e-ink/fonts/, and copy the .ef reading font or extended-fonts.fontpack.", "在電腦上開啟裝置磁碟，進入 metalio/e-ink/fonts/，複製 .ef 閱讀字型或 extended-fonts.fontpack。") \
    X(BOOK_FONT_HELP_USB_4_TITLE, "4. 安全退出", "4. Eject safely", "4. 安全退出") \
    X(BOOK_FONT_HELP_USB_4, "复制完成后，先在电脑上安全弹出磁盘，再回到设备点击「停用模拟 U 盘」，然后拔线。若显示「电脑占用中」或「导出中」，请等待结束。", "After copying, eject the disk on the computer, disable the USB disk on the device, then unplug. If the device says the computer is busy or exporting, wait until it finishes.", "複製完成後，先在電腦上安全退出磁碟，再回到裝置點按「停用模擬隨身碟」，然後拔線。若顯示「電腦佔用中」或「匯出中」，請等待結束。") \
    X(BOOK_FONT_HELP_AP, "AP 传输", "AP transfer", "AP 傳輸") \
    X(BOOK_FONT_HELP_AP_1_TITLE, "1. 打开热点", "1. Open the hotspot", "1. 開啟熱點") \
    X(BOOK_FONT_HELP_AP_1, "在主页点击「传输」，然后选择 AP 传输。", "On Home, open Transfer and choose AP transfer.", "在首頁點按「傳輸」，然後選擇 AP 傳輸。") \
    X(BOOK_FONT_HELP_AP_2_TITLE, "2. 连接并打开网页", "2. Connect and open the page", "2. 連線並開啟網頁") \
    X(BOOK_FONT_HELP_AP_2, "手机或电脑连接设备屏幕显示的 Wi-Fi 热点，在浏览器打开设备显示的地址，通常为 http://192.168.4.1/。", "Connect a phone or computer to the Wi-Fi hotspot shown on the device, then open the address it displays, usually http://192.168.4.1/.", "手機或電腦連線裝置螢幕顯示的 Wi-Fi 熱點，在瀏覽器開啟裝置顯示的位址，通常為 http://192.168.4.1/。") \
    X(BOOK_FONT_HELP_AP_3_TITLE, "3. 上传字体", "3. Upload the font", "3. 上傳字型") \
    X(BOOK_FONT_HELP_AP_3, "在网页文件管理器中打开 /metalio/e-ink/fonts/，上传 .ef 阅读字体或 extended-fonts.fontpack。", "In the web file manager, open /metalio/e-ink/fonts/ and upload the .ef reading font or extended-fonts.fontpack.", "在網頁檔案管理員中開啟 /metalio/e-ink/fonts/，上傳 .ef 閱讀字型或 extended-fonts.fontpack。") \
    X(BOOK_FONT_HELP_AP_4_TITLE, "4. 结束传输", "4. Finish the transfer", "4. 結束傳輸") \
    X(BOOK_FONT_HELP_AP_4, "等待网页显示上传完成并核对位置。退出设备的传输页，然后断开设备热点。", "Wait until the page shows the upload is complete and check the location. Leave Transfer on the device, then disconnect from the hotspot.", "等待網頁顯示上傳完成並核對位置。離開裝置的傳輸頁，然後中斷裝置熱點連線。") \
    X(BOOK_PATH_INVALID, "路径无效", "Invalid path", "路徑無效") \
    X(BOOK_READ_DURATION, "阅读时长", "Total time", "閱讀時長") \
    X(BOOK_READ_FAIL, "读取失败", "Read failed", "讀取失敗") \
    X(BOOK_READ_PCT_FMT, "已阅读%d.%d%%", "Read %d.%d%%", "已閱讀%d.%d%%") \
    X(BOOK_RECENT, "最近阅读", "Recent", "最近閱讀") \
    X(BOOK_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d") \
    X(BOOK_READING_SYNC, "上传进度", "Sync progress", "上傳進度") \
    X(BOOK_READING_SYNC_RUNNING, "本地进度上传云端中", "Syncing progress…", "本機進度上傳雲端中") \
    X(BOOK_READING_SYNC_DONE, "本地进度上传云端成功", "Progress synced", "本機進度上傳雲端成功") \
    X(BOOK_READING_SYNC_FAILED_FMT, "本地进度上传云端失败（%d），请重试", "Sync failed (%d). Try again.", "本機進度上傳雲端失敗（%d），請重試") \
    X(BOOK_DELETING, "正在删除，请等待操作结束...", "Deleting. Please wait for the operation to finish...", "正在刪除，請等待操作結束...") \
    X(BOOK_WORKING, "正在移动，请稍候…", "Moving, please wait...", "正在移動，請稍候…") \
    X(BOOK_MOVE_TO, "移动至", "Move to", "移動至") \
    X(BOOK_STOPPING, "正在停止，请等待当前操作完成", "Stopping after the current operation...", "正在停止，請等待目前操作完成") \
    X(BOOK_SHELF_TITLE, "我的书架", "My bookshelf", "我的書架") \
    X(BOOK_SEARCH_HINT, "搜索全部书籍", "Search all books", "搜尋全部書籍") \
    X(PINYIN_DICT_MISSING, "中文词表不存在，请下载", "No Chinese dictionary", "中文詞表不存在，請放入 SD 詞庫包") \
    X(PINYIN_DICT_INVALID, "中文词表无效，请重新下载", "Invalid Chinese dictionary", "中文詞表無效，請重新放入 SD 詞庫包") \
    X(DICTIONARY_FETCH_FAILED, "无法获取词表，请稍后重试", "Could not retrieve the dictionary. Try again later.", "無法取得詞表，請稍後重試") \
    X(DICTIONARY_PROGRESS_FMT, "下载中\n%d%%", "Downloading\n%d%%", "下載中\n%d%%") \
    X(PINYIN_DICT_UNAVAILABLE, "中文词表不可用，请检查词表", "Chinese dictionary unavailable. Check dictionary.", "中文詞表不可用，請檢查詞表") \
    X(PINYIN_MODE_KEY, "中", "CN", "中") \
    X(PINYIN_INPUT_FULL, "关键词已达长度上限，请删除部分文字", "Keyword is too long. Delete some text.", "關鍵詞已達長度上限，請刪除部分文字") \
    X(PINYIN_TOO_LONG, "连续字母过长，请先选择候选词", "Too many letters. Select a candidate first.", "連續字母過長，請先選擇候選詞") \
    X(BOOK_SEARCH_EMPTY, "未找到匹配的书籍", "No matching books.", "未找到匹配的書籍") \
    X(BOOK_SELECT_ALL_SHORT, "全选", "All", "全選") \
    X(BOOK_NO_SUBFOLDERS, "没有子文件夹", "No subfolders", "沒有子資料夾") \
    X(BOOK_FOLDER_EMPTY, "文件夹为空", "Folder is empty", "資料夾為空") \
    X(BOOK_START, "开始阅读", "Start reading", "開始閱讀") \
    X(BOOK_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable", "儲存目錄不可用") \
    X(BOOK_TAP_ZONE_BACK, "返回", "Back", "返回") \
    X(BOOK_TAP_ZONE_FULL_REFRESH, "全刷一次", "Full refresh", "全螢幕更新一次") \
    X(BOOK_TAP_ZONE_MENU, "菜单", "Menu", "選單") \
    X(BOOK_TAP_ZONE_NEXT, "下一页", "Next", "下一頁") \
    X(BOOK_TAP_ZONE_NONE, "无", "None", "無") \
    X(BOOK_TAP_ZONE_PREV, "上一页", "Prev", "上一頁") \
    X(BOOK_TAP_ZONES_PICK, "选择动作", "Choose action", "選擇動作") \
    X(BOOK_TAP_ZONES_RESET, "恢复默认", "Reset", "還原預設") \
    X(BOOK_TAP_ZONES_TITLE, "触摸分区", "Tap zones", "觸控分割槽") \
    X(BOOK_TOC, "目录", "Contents", "目錄") \
    X(BOOK_TOC_BUILDING, "目录识别中…", "Finding contents...", "目錄識別中…") \
    X(BOOK_TOC_HOME, "首页", "Home", "首頁") \
    X(BOOK_TOC_EMPTY, "暂无目录", "No contents", "尚無目錄") \
    X(BOOK_TOC_PAGE_FMT, "目录 %d/%d", "Contents %d/%d", "目錄 %d/%d") \
    X(BOOK_UNDERLINE, "下划线", "Underline", "下畫線") \
    X(BOOK_UNDERLINE_DASHED, "虚线", "Dashed", "虛線") \
    X(BOOK_UNDERLINE_SOLID, "实线", "Solid", "實線") \
    X(BOOK_WRITE_FAIL, "写文件失败", "Write failed", "寫檔案失敗") \
    X(CLOUD_API_ERROR, "接口返回错误", "API error", "介面返回錯誤") \
    X(CLOUD_CANCELLED, "已取消", "Cancelled", "已取消") \
    X(CLOUD_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗") \
    X(CLOUD_CONNECTING_NET, "正在联网…", "Connecting…", "正在連線…") \
    X(CLOUD_DATA_FORMAT_ERR, "数据格式错误", "Bad data format", "資料格式錯誤") \
    X(TRANSFER_WAITING, "等待中", "Waiting", "等待中") \
    X(TRANSFER_CANCELLING, "取消中", "Cancelling", "取消中") \
    X(CLOUD_DOWNLOAD, "下载", "Download", "下載") \
    X(CLOUD_DOWNLOADED, "已下载", "Downloaded", "已下載") \
    X(CLOUD_CONVERTING, "转换中", "Converting", "轉換中") \
    X(CLOUD_CONVERTING_FMT, "转换中 %d%%", "Converting %d%%", "轉換中 %d%%") \
    X(CLOUD_CONVERT_FAILED, "转换失败", "Conversion failed", "轉換失敗") \
    X(CLOUD_CONVERT_FAILED_TIMEOUT, "转换失败：超时", "Conversion failed: timed out", "轉換失敗：逾時") \
    X(CLOUD_CONVERT_FAILED_UNSUPPORTED, "转换失败：格式不支持", "Conversion failed: unsupported format", "轉換失敗：格式不支援") \
    X(CLOUD_CONVERT_FAILED_SOURCE, "转换失败：来源无法读取", "Conversion failed: source unavailable", "轉換失敗：來源無法讀取") \
    X(CLOUD_CONVERT_FAILED_TOO_LARGE, "转换失败：档案过大", "Conversion failed: file too large", "轉換失敗：檔案過大") \
    X(CLOUD_UPDATE_AVAILABLE, "有更新", "Update", "有更新") \
    X(CLOUD_PROCESSING, "处理中", "Processing", "處理中") \
    X(CLOUD_SYNCING, "同步中", "Syncing", "同步中") \
    X(CLOUD_SYNC_PENDING, "待同步", "Sync pending", "待同步") \
    X(CLOUD_DOWNLOAD_COUNTS_FMT, "已完成 %u / 等待下载 %u", "Completed %u / Waiting %u", "已完成 %u / 等待下載 %u") \
    X(CLOUD_DOWNLOAD_FAIL, "下载失败", "Download failed", "下載失敗") \
    X(CLOUD_EMPTY_ALL, "暂无文件", "No files", "尚無檔案") \
    X(CLOUD_EMPTY_BOOK, "暂无书籍", "No books", "尚無書籍") \
    X(CLOUD_EMPTY_APP, "暂无应用", "No apps", "尚無應用程式") \
    X(CLOUD_EMPTY_FONT, "暂无字体", "No fonts", "尚無字型") \
    X(CLOUD_EMPTY_WALLPAPER, "暂无壁纸", "No Walls", "尚無桌布") \
    X(CLOUD_JSON_CREATE_FAIL, "JSON 创建失败", "JSON create failed", "JSON 建立失敗") \
    X(CLOUD_JSON_PARSE_FAIL, "JSON 解析失败", "JSON parse failed", "JSON 解析失敗") \
    X(CLOUD_JSON_SERIALIZE_FAIL, "JSON 序列化失败", "JSON serialize failed", "JSON 序列化失敗") \
    X(CLOUD_MISSING_TASK_ID, "缺少 taskId", "Missing taskId", "缺少 taskId") \
    X(CLOUD_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網") \
    X(CLOUD_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒") \
    X(CLOUD_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL", "缺少下載位址") \
    X(CLOUD_NO_NETWORK, "无网络", "No network", "無網路") \
    X(CLOUD_NO_SD, "未检测到 SD 卡", "No SD card", "未偵測到 SD 卡") \
    X(CLOUD_PATH_INVALID, "路径无效", "Invalid path", "路徑無效") \
    X(CLOUD_PENDING, "Google Drive", "Google Drive", "Google Drive") \
    X(CLOUD_PLEASE_WAIT, "请稍候", "Please wait", "請稍候") \
    X(CLOUD_REFRESH, "刷新", "Refresh", "重新整理") \
    X(CLOUD_REFRESHING, "刷新中…", "Refreshing…", "重新整理中…") \
    X(CLOUD_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗") \
    X(CLOUD_FETCH_FAIL, "获取列表失败，请检查网络后重试", "Failed to fetch the list. Check your network and try again.", "取得清單失敗，請檢查網路後重試") \
    X(CLOUD_FILE_EXISTS, "此位置已有同名文件", "A file with this name already exists", "此位置已有同名檔案") \
    X(CLOUD_APP_CONFLICT_FMT, "%s\n当前版本 %s\n推送版本 %s", "%s\nInstalled %s\nIncoming %s", "%s\n目前版本 %s\n推送版本 %s") \
    X(CLOUD_REINSTALL, "重新安装", "Reinstall", "重新安裝") \
    X(CLOUD_KEEP_CURRENT, "保留当前版本", "Keep current version", "保留目前版本") \
    X(CLOUD_CONFLICT_FMT, "此位置已有同名文件\n%s\n请选择处理方式", "File already exists\n%s\nChoose an action", "此位置已有同名檔案\n%s\n請選擇處理方式") \
    X(CLOUD_KEEP_BOTH, "保留两份", "Keep both", "保留兩份") \
    X(CLOUD_SKIP_FILE, "跳过此文件", "Skip file", "略過此檔案") \
    X(CLOUD_REPLACE_FILE, "覆盖原文件", "Replace file", "覆蓋原檔案") \
    X(CLOUD_SAVE_FAIL, "保存失败", "Save failed", "儲存失敗") \
    X(CLOUD_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable", "儲存目錄不可用") \
    X(CLOUD_SYNC_FAIL, "同步失败", "Sync failed", "同步失敗") \
    X(CLOUD_TAB_ALL, "全部", "All", "全部") \
    X(CLOUD_TAB_APP, "Drive", "Drive", "Drive") \
    X(CLOUD_TAB_AP, "AP传输", "Hotspot", "AP傳輸") \
    X(CLOUD_TAB_USB, "USB传输", "USB", "USB傳輸") \
    X(CLOUD_AP_STEP1, "第一步", "Step 1", "第一步") \
    X(CLOUD_AP_JOIN, "连接设备热点，或扫码连接", "Join the hotspot, or scan to join", "連線裝置熱點，或掃描 QR Code 連線") \
    X(CLOUD_AP_SSID_FMT, "WiFi名称：%s", "Wi-Fi: %s", "WiFi名稱：%s") \
    X(CLOUD_AP_STEP2, "第二步", "Step 2", "第二步") \
    X(CLOUD_AP_OPEN, "用浏览器打开以下地址：", "Open this address in a browser:", "用瀏覽器開啟以下位址：") \
    X(CLOUD_AP_HINT, "或扫码打开地址", "Or scan to open it", "或掃描 QR Code 開啟位址") \
    X(CLOUD_AP_OPENING, "AP打开中...", "Starting hotspot...", "AP開啟中...") \
    X(CLOUD_AP_FAIL, "热点启动失败", "Hotspot failed to start", "熱點啟動失敗") \
    X(CLOUD_AP_FAIL_INIT, "WiFi初始化失败", "Wi-Fi init failed", "WiFi初始化失敗") \
    X(CLOUD_AP_FAIL_START, "热点打开失败", "Hotspot failed to start", "熱點開啟失敗") \
    X(CLOUD_AP_FAIL_HTTP, "网页服务启动失败", "Web page failed to start", "網頁服務啟動失敗") \
    X(CLOUD_WIFI_FAIL, "WiFi连接失败", "Wi-Fi connection failed", "WiFi連線失敗") \
    X(CLOUD_CELLULAR_NEED_WIFI, "当前为4G联网，请切换到Wi-Fi后重试", "Using 4G. Switch to Wi-Fi and try again.", "目前為4G 連線，請切換到Wi-Fi後重試") \
    X(CLOUD_USB_WAY, "方式一", "Method", "方式一") \
    X(CLOUD_TAB_BOOK, "书籍", "Books", "書籍") \
    X(CLOUD_TAB_APPS, "应用", "Apps", "應用程式") \
    X(CLOUD_TAB_FONT, "字体", "Fonts", "字型") \
    X(CLOUD_TAB_WALLPAPER, "壁纸", "Walls", "桌布") \
    X(CLOUD_TASK_FAIL, "任务失败", "Task failed", "任務失敗") \
    X(CLOUD_TYPE_BOOK, "书籍", "Book", "書籍") \
    X(CLOUD_TYPE_APP, "应用", "App", "應用程式") \
    X(CLOUD_TYPE_FONT, "字体", "Font", "字型") \
    X(CLOUD_TYPE_WALLPAPER, "壁纸", "Walls", "桌布") \
    X(CLOUD_UNKNOWN_TYPE, "未知类型", "Unknown type", "未知型別") \
    X(COMMON_DELETE, "删除", "Delete", "刪除") \
    X(COMMON_DELETE_CONFIRM, "确认删除所选内容？", "Delete the selected content?", "確認刪除所選內容？") \
    X(COMMON_OFF, "关闭", "Off", "關閉") \
    X(COMMON_ON, "开启", "On", "開啟") \
    X(STANDBY_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗") \
    X(STANDBY_DATE_FMT, "%02d月%02d日", "%02d/%02d", "%02d月%02d日") \
    X(STANDBY_DATE_PLACEHOLDER, "--月--日", "--/--", "--月--日") \
    X(STANDBY_DECODE_FAIL, "解码失败", "Decode failed", "解碼失敗") \
    X(STANDBY_EMPTY_TODO, "暂无待办", "No todos", "尚無待辦") \
    X(STANDBY_INFO_TODAY, "今日", "Today", "今日") \
    X(STANDBY_INFO_LUNAR_FMT, "%s·农历%s", "%s", "%s·農曆%s") \
    X(STANDBY_NO_DATA, "无数据", "No data", "無資料") \
    X(STANDBY_NO_NETWORK, "无网络", "No network", "無網路") \
    X(STANDBY_NO_TODO_CACHE, "暂无清单缓存", "No task cache", "尚無清單快取") \
    X(STANDBY_NO_WEATHER, "无天气", "No weather", "無天氣") \
    X(STANDBY_PARSE_FAIL, "解析失败", "Parse failed", "解析失敗") \
    X(STANDBY_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗") \
    X(STANDBY_WEATHER_FAIL, "天气失败", "Weather failed", "天氣失敗") \
    X(STANDBY_WP_NOT_FOUND, "未找到待机壁纸", "Standby wallpaper not found", "未找到待機桌布") \
    X(STANDBY_COVER_PAGE_FMT, "第 %d / %d 页", "Page %d / %d", "第 %d / %d 頁") \
    X(WALLPAPER_ADJUST, "调整", "Adjust", "調整") \
    X(WALLPAPER_CHIP_SHUTDOWN, "关机", "Power-off", "關機") \
    X(WALLPAPER_CHIP_STANDBY, "待机", "Standby", "待機") \
    X(WALLPAPER_DELETE_BTN, "删除壁纸", "Delete wallpaper", "刪除桌布") \
    X(WALLPAPER_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗") \
    X(WALLPAPER_DELETE_START_FAIL, "删除启动失败", "Failed to start delete", "刪除啟動失敗") \
    X(WALLPAPER_DELETING, "正在删除…", "Deleting…", "正在刪除…") \
    X(WALLPAPER_EMPTY_FMT, "暂无壁纸\n请放到 %s", "No wallpapers\nPlace in %s", "尚無桌布\n請放到 %s") \
    X(WALLPAPER_ENABLE_FAIL, "启用失败", "Enable failed", "啟用失敗") \
    X(WALLPAPER_FILE_MISSING, "文件不存在", "File not found", "檔案不存在") \
    X(WALLPAPER_LOADING, "加载中…", "Loading…", "載入中…") \
    X(WALLPAPER_ENTER_LOADING, "壁纸正在加载中...", "Loading wallpaper...", "桌布正在載入中...") \
    X(WALLPAPER_MIRROR_H, "镜像", "Mirror", "映象") \
    X(WALLPAPER_NAME_INVALID, "文件名无效", "Invalid filename", "檔名無效") \
    X(WALLPAPER_OVERWRITE, "覆盖", "Overwrite", "覆蓋") \
    X(WALLPAPER_PATH_INVALID, "路径无效", "Invalid path", "路徑無效") \
    X(WALLPAPER_ROTATE_LEFT, "左转", "Left", "左轉") \
    X(WALLPAPER_ROTATE_RIGHT, "右转", "Right", "右轉") \
    X(WALLPAPER_SAVE, "保存", "Save", "儲存") \
    X(WALLPAPER_SAVE_AS, "另存为", "Save as", "另存新檔") \
    X(WALLPAPER_SAVE_FAIL, "保存失败", "Save failed", "儲存失敗") \
    X(WALLPAPER_SAVING, "正在保存…", "Saving…", "正在儲存…") \
    X(WALLPAPER_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d") \
    X(WALLPAPER_SET_SHUTDOWN, "设为关机", "Set as power-off", "設為關機") \
    X(WALLPAPER_SET_STANDBY, "设为待机", "Set as standby", "設為待機") \
    X(WALLPAPER_SET_READING, "设为阅读背景", "Set as reading background", "設為閱讀背景") \
    X(WALLPAPER_READING_ON, "已设为阅读背景", "Reading background selected", "已設為閱讀背景") \
    X(WALLPAPER_DISPLAY_MODE, "显示方式", "Display mode", "顯示方式") \
    X(WALLPAPER_DECODE_FAIL_CODE, "解码失败（%u）", "Decode failed (%u)", "解碼失敗（%u）") \
    X(WALLPAPER_MODE_FULLSCREEN, "全屏壁纸", "Fullscreen wallpaper", "全螢幕桌布") \
    X(WALLPAPER_MODE_OVERLAY, "透明壁纸", "Transparent wallpaper", "透明桌布") \
    X(WALLPAPER_MODE_INFO, "全屏+信息", "Fullscreen + info", "全螢幕＋資訊") \
    X(WALLPAPER_INFO_TODOS_ON, "显示清单", "Show list", "顯示清單") \
    X(WALLPAPER_INFO_TODOS_OFF, "隐藏清单", "Hide list", "隱藏清單") \
    X(WALLPAPER_READ_COVER_HINT, "阅读中待机将优先显示书籍封面，可至设置 > 电源调整", "While reading, standby shows the book cover first. Adjust in Settings > Power", "閱讀中待機將優先顯示書籍封面，可至設定 > 電源調整") \
    X(WALLPAPER_CLEAR_SELECTION, "取消设置", "Clear selection", "取消設定") \
    X(WALLPAPER_SHUTDOWN_ON, "已设为关机", "Power-off selected", "已設為關機") \
    X(WALLPAPER_STANDBY_ON, "已设为待机", "Standby selected", "已設為待機") \
    X(SETTINGS_DEVICE_INFORMATION, "用户信息", "User information", "使用者資訊") \
    X(SETTINGS_CONVERSATION_SPEECH_SETTINGS, "语音设置", "Speech settings", "語音設定") \
    X(SETTINGS_CONVERSATION_CLOUD_SERVICE, "云服务", "Cloud service", "雲端服務") \
    X(SETTINGS_CONVERSATION_BAIWEN_AI, "百问AI", "Baiwen AI", "百問AI") \
    X(SETTINGS_CONVERSATION_XIAOZHI_AI, "小智AI", "Xiaozhi AI", "小智AI") \
    X(SETTINGS_CONVERSATION_XIAOZHI_SELFHOST_AI, "小智自架", "Xiaozhi Self-hosted", "小智自架") \
    X(SETTINGS_CONVERSATION_NETEASE_AI, "网易AI", "NetEase AI", "網易AI") \
    X(SETTINGS_FONT_DEFAULT_FONT, "默认字体", "Default font", "預設字型") \
    X(SETTINGS_FONT_LOAD_FORMAT, "字体格式无效或不支持，请选择其他字体", "Invalid or unsupported font. Choose another font.", "字型格式無效或不支援，請選擇其他字型") \
    X(SETTINGS_FONT_THE_WORLD_IS_FULL_OF_STORIES_MAKE_TIME_FOR_A_LITTLE_READING_01234, "山川湖海，万物有声。\n阅读，让每一刻更从容。\n0123456789  ABCDEFG\n设置 · 首页 · 返回", "The world is full of stories.\nMake time for a little reading.\n0123456789  ABCDEFG\nSettings · Home · Back", "山川湖海，萬物有聲。\n閱讀，讓每一刻更從容。\n0123456789  ABCDEFG\n設定 · 首頁 · 返回") \
    X(SETTINGS_FONT_APPLY, "应用", "Apply", "應用程式") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN, "暂时无法应用，请重试", "Unable to apply. Try again.", "暫時無法套用，請重試") \
    X(SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN, "暂时无法预览，请重试", "Unable to preview. Try again.", "暫時無法預覽，請重試") \
    X(SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER, "内存暂不足，请稍后重试", "Not enough memory. Try again later.", "記憶體暫不足，請稍後重試") \
    X(SETTINGS_FONT_SYSTEM_FONT, "系统字体", "System font", "系統字型") \
    X(SETTINGS_FONT_UNABLE_TO_READ_THE_FONT_LIST_TRY_AGAIN_LATER, "暂时无法读取字体列表，请稍后重试", "Unable to read the font list. Try again later.", "暫時無法讀取字型清單，請稍後重試") \
    X(SETTINGS_FONT_AVAILABLE_FONTS, "可用字体", "Available fonts", "可用字型") \
    X(SETTINGS_FONT_OFFICIAL_GUIDE, "补全官方字体说明", "Official font guide", "補齊官方字型說明") \
    X(SETTINGS_FONT_OPERATION_HELP, "操作说明", "Instructions", "操作說明") \
    X(SETTINGS_SCREEN_CALIBRATION, "屏幕校准", "Screen calibration", "螢幕校準") \
    X(SETTINGS_VCOM_CALIBRATION, "VCOM 校准值", "VCOM calibration", "VCOM 校準值") \
    X(SETTINGS_HAPTIC_SWITCH, "震动开关", "Haptic switch", "震動開關") \
    X(SETTINGS_KEYS_COULD_NOT_SAVE_CHECK_THE_SD_CARD, "保存失败，请检查 SD 卡", "Could not save. Check the SD card.", "儲存失敗，請檢查 SD 卡") \
    X(SETTINGS_KEYS_SD_UNAVAILABLE_CHANGES_APPLY_TO_THIS_SESSION_ONLY, "SD 卡不可用，设置仅本次生效", "SD unavailable. Changes apply to this session only.", "SD 卡不可用，設定僅本次生效") \
    X(SETTINGS_KEYS_ASSIGNMENTS_CHANGED_PLEASE_CHOOSE_AGAIN, "绑定已变化，请重新选择", "Assignments changed. Please choose again.", "綁定已變化，請重新選擇") \
    X(SETTINGS_KEYS_ASSIGN_EXIT_STANDBY_TO_ANOTHER_PHYSICAL_KEY_FIRST, "请先将退出待机绑定到其它实体按键", "Assign exit standby to another physical key first.", "請先將退出待機綁定到其他實體按鍵") \
    X(SETTINGS_KEYS_ASSIGN_POWER_OFF_TO_ANOTHER_KEY_FIRST, "请先将关机绑定到其它按键", "Assign power off to another key first.", "請先將關機綁定到其他按鍵") \
    X(SETTINGS_KEYS_ASSIGN_ANYWAY, "仍然设置", "Assign anyway", "仍然設定") \
    X(SETTINGS_KEYS_THIS_FUNCTION_IS_ALREADY_ASSIGNED_SHARE_IT, "功能已被其他按键使用，是否共用？", "This function is already assigned. Share it?", "功能已被其他按鍵使用，是否共用？") \
    X(SETTINGS_KEYS_LONG_PRESS, "长按", "Long press", "長按") \
    X(SETTINGS_KEYS_SHORT_PRESS, "短按", "Short press", "短按") \
    X(SETTINGS_KEYS_PAGE_FUNCTIONS, "局部功能", "Page functions", "區域功能") \
    X(SETTINGS_KEYS_GLOBAL_FUNCTIONS, "全局功能", "Global functions", "全域功能") \
    X(SETTINGS_KEYS_EXIT_STANDBY_REQUIRES_A_PHYSICAL_KEY_S_SHORT_PRESS_BOTTOM_KEYS_AN, "退出待机仅支持实体键短按，底部按键和长按不可设置。\n退出待机和关机须保留按键绑定。\n按住录音仅支持非电源键长按。\n更换必留功能前，先绑定其他按键。\n全局与局部功能可同时设置，适用页面优先执行局部功能，其他页面执行全局功能。\n再次选择可取消该功能，“不执行操作”清空当前短按或长按绑定。", "Exit standby requires a physical key's short press; bottom keys and long presses are unavailable.\nKeep bindings for exit standby and power off.\nHold to record requires a non-power key's long press.\nAssign a replacement before removing a required binding.\nGlobal and page functions can coexist. Page functions take priority on supported pages; other pages use the global function.\nSelect again to remove a function; No action clears this press assignment.", "退出待機僅支援實體鍵短按，底部按鍵和長按不可設定。\n退出待機和關機須保留按鍵綁定。\n按住錄音僅支援非電源鍵長按。\n更換必留功能前，先綁定其他按鍵。\n全域與區域功能可同時設定，適用頁面優先執行區域功能，其他頁面執行全域功能。\n再次選擇可取消該功能，「不執行操作」清空目前短按或長按綁定。") \
    X(SETTINGS_KEYS_FUNCTION_HELP, "功能说明", "Function help", "功能說明") \
    X(SETTINGS_KEYS_NOTE, "注意", "Note", "注意") \
    X(SETTINGS_KEYS_RESTORE_DEFAULT_SETTINGS, "恢复默认设置", "Restore default settings", "還原預設值") \
    X(SETTINGS_KEYS_GESTURE_SWITCH, "手势开关", "Gesture switch", "手勢開關") \
    X(SETTINGS_KEYS_GESTURE_RECOGNITION, "手势识别", "Gesture recognition", "手勢識別") \
    X(SETTINGS_KEYS_CUSTOMIZATION_GUIDE, "功能自定义说明", "Customization guide", "功能自訂說明") \
    X(SETTINGS_KEYS_NOTES_ON_CUSTOMIZING_KEY_FUNCTIONS, "一些按键自定义功能时需要注意的事项", "Notes on customizing key functions.", "一些按鍵自訂功能時需要注意的事項") \
    X(SETTINGS_KEYS_CUSTOM_FUNCTIONS, "自定义功能", "Custom functions", "自訂功能") \
    X(SETTINGS_KEYS_RESTORE_DEFAULTS, "恢复默认设置", "Restore defaults", "還原預設值") \
    X(SETTINGS_KEYS_RESET_KEY_FUNCTIONS, "重置按键功能", "Reset key functions", "重設按鍵功能") \
    X(SETTINGS_LOG_LOG_SETTINGS, "日志设置", "Log settings", "日誌設定") \
    X(SETTINGS_LOG_COLLECT_LOGS, "采集运行日志", "Collect logs", "蒐集執行日誌") \
    X(SETTINGS_LOG_LOCAL_LOGS, "本地日志", "Local logs", "本地日誌") \
    X(SETTINGS_LOG_LAST_UPDATED, "最近更新时间", "Last updated", "最近更新時間") \
    X(SETTINGS_LOG_LOG_ACTIONS, "日志操作", "Log actions", "日誌操作") \
    X(SETTINGS_NOT_CONNECTED, "未连接", "Not connected", "未連線") \
    X(SETTINGS_4G_SIGNAL, "信号", "Signal", "訊號") \
    X(SETTINGS_WI_FI_SIGNAL, "Wi-Fi 信号", "Wi-Fi signal", "Wi-Fi 訊號") \
    X(SETTINGS_NETWORK_INFORMATION, "网络信息", "Network information", "網路資訊") \
    X(SETTINGS_PAGE_TURNER_SETTINGS, "翻页器设置", "Page turner settings", "翻頁器設定") \
    X(SETTINGS_D_MIN, "%d 分钟", "%d min", "%d 分鐘") \
    X(SETTINGS_ENGLISH, "简体中文", "English", "繁體中文") \
    X(SETTINGS_CONNECTIONS, "连接", "Connections", "連線") \
    X(SETTINGS_DISPLAY, "显示", "Display", "顯示") \
    X(SETTINGS_PREFERENCES, "使用偏好", "Preferences", "使用偏好") \
    X(SETTINGS_SYSTEM, "系统", "System", "系統") \
    X(SETTINGS_KEYS_GESTURES, "按键与手势", "Keys & gestures", "按鍵與手勢") \
    X(SETTINGS_SCREEN, "屏幕", "Screen", "螢幕") \
    X(SETTINGS_PREPARING_NETWORK, "正在准备网络…", "Preparing network...", "正在準備網路…") \
    X(SETTINGS_WI_FI_IS_OFF, "Wi-Fi 已关闭", "Wi-Fi is off.", "Wi-Fi 已關閉") \
    X(SETTINGS_WIFI_NETWORK_NAME, "网络名称", "Network name", "網路名稱") \
    X(SETTINGS_WIFI_STATUS, "状态", "Status", "狀態") \
    X(SETTINGS_WIFI_NOT_NEARBY, "未在附近", "Not nearby", "未在附近") \
    X(SETTINGS_WIFI_SIGNAL_STRENGTH, "信号强度", "Signal strength", "訊號強度") \
    X(SETTINGS_WIFI_SECURITY, "安全性", "Security", "安全性") \
    X(SETTINGS_WIFI_FORGET_NETWORK, "忘记网络", "Forget network", "忘記網路") \
    X(SETTINGS_WIFI_SAVED_NETWORKS, "已保存的网络", "Saved networks", "已儲存的網路") \
    X(SETTINGS_WIFI_OTHER_NETWORKS, "其它网络", "Other networks", "其他網路") \
    X(SETTINGS_WIFI_SCANNING_NEARBY_NETWORKS, "正在扫描附近网络…", "Scanning nearby networks...", "正在掃描附近網路…") \
    X(SETTINGS_WIFI_NO_NEARBY_NETWORKS, "未发现附近网络", "No nearby networks", "未發現附近網路") \
    X(SETTINGS_TEST_MODES, "测试模式", "Test modes", "測試模式") \
    X(SETTINGS_SYSTEM_ACTIONS, "系统操作", "System actions", "系統操作") \
    X(COMMON_CONFIRM, "确认", "Confirm", "確認") \
    X(SETTINGS_FACTORY_RESET, "恢复出厂设置", "Factory reset", "回復原廠設定") \
    X(SETTINGS_FACTORY_RESET_QUESTION, "恢复出厂设置并重启？", "Restore factory settings and restart?", "回復原廠設定並重新啟動？") \
    X(SETTINGS_FACTORY_RESET_NO_CARD, "SD 卡不可用，卡上文件无法清除。仍要恢复出厂设置并重启？", "SD card unavailable. Files on it will remain. Restore factory settings and restart?", "SD 卡無法使用，卡上檔案無法清除。仍要回復原廠設定並重新啟動？") \
    X(SETTINGS_FACTORY_RESETTING, "正在恢复设置…", "Restoring settings...", "正在回復設定…") \
    X(SETTINGS_FACTORY_RESET_FAILED, "恢复未完成，请检查 SD 卡后重试", "Reset incomplete. Check the SD card and retry.", "回復未完成，請檢查 SD 卡後重試") \
    X(BOOK_BOOKMARK_CANNOT_READ_BOOKMARKS, "无法读取书签文件", "Cannot read bookmarks", "無法讀取書籤檔案") \
    X(BOOK_BOOKMARK_BOOKMARK_FILE_IS_DAMAGED, "书签文件损坏", "Bookmark file is damaged", "書籤檔案損壞") \
    X(BOOK_BOOKMARK_BOOKMARK_VERIFICATION_FAILED, "书签文件校验失败", "Bookmark verification failed", "書籤檔案驗證失敗") \
    X(BOOK_BOOKMARK_UNSUPPORTED_BOOKMARK_FILE, "不支持的书签文件", "Unsupported bookmark file", "不支援的書籤檔案") \
    X(BOOK_BOOKMARK_THE_BOOK_HAS_CHANGED_ORIGINAL_BOOKMARKS_CANNOT_BE_LOCATED, "书籍已变更，原书签无法定位", "The book has changed. Original bookmarks cannot be located.", "書籍已變更，原書籤無法定位") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_READ_BOOKMARKS, "内存不足，无法读取书签", "Not enough memory to read bookmarks", "記憶體不足，無法讀取書籤") \
    X(BOOK_BOOKMARK_CANNOT_SAVE_BOOKMARKS_CHECK_THE_SD_CARD, "书签保存失败，请检查 SD 卡", "Cannot save bookmarks. Check the SD card.", "書籤儲存失敗，請檢查 SD 卡") \
    X(BOOK_BOOKMARK_NO_VALID_TEXT_POSITION, "无有效正文位置", "No valid text position", "無有效正文位置") \
    X(BOOK_BOOKMARK_BOOKMARK_LIMIT_REACHED_256, "书签已满（最多256条）", "Bookmark limit reached (256)", "書籤已滿（最多256條）") \
    X(BOOK_BOOKMARK_NO_MORE_BOOKMARK_IDS_AVAILABLE, "书签编号已满", "No more bookmark IDs available", "書籤編號已滿") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_SAVE_BOOKMARKS, "内存不足，无法保存书签", "Not enough memory to save bookmarks", "記憶體不足，無法儲存書籤") \
    X(BOOK_BOOKMARK_NOT_ENOUGH_MEMORY_TO_REMOVE_BOOKMARKS, "内存不足，无法移除书签", "Not enough memory to remove bookmarks", "記憶體不足，無法移除書籤") \
    X(SETTINGS_SYSTEM_FONT_APPLIED_SUCCESSFULLY, "系统字体应用成功", "System font applied successfully", "系統字型套用成功") \
    X(SETTINGS_OK, "确定", "OK", "確定") \
    X(SETTINGS_FONT_RESTORE_FAILED, "系统字体恢复失败，已使用默认字体。请检查 SD 卡和字体文件。", "Could not restore the system font. Using the default font. Check the SD card and font file.", "系統字型還原失敗，已使用預設字型。請檢查 SD 卡和字型檔案。") \
    X(SETTINGS_KEYS_NO_ACTION, "不执行操作", "No action", "不執行操作") \
    X(SETTINGS_KEYS_HELP_DO_NOTHING, "不执行操作。", "Do nothing.", "不執行操作。") \
    X(SETTINGS_KEYS_FULL_REFRESH, "全刷", "Full refresh", "全螢幕更新") \
    X(SETTINGS_KEYS_HELP_REFRESH_THE_SCREEN_TO_CLEAR_GHOSTING, "全屏刷新一次，清除残影。", "Refresh the screen to clear ghosting.", "全螢幕重新整理一次，清除殘影。") \
    X(SETTINGS_KEYS_HELP_GO_BACK_ONE_LEVEL_OR_CLOSE_THE_DIALOG, "返回上一层或关闭当前弹窗。", "Go back one level or close the dialog.", "返回上一層或關閉目前對話方塊。") \
    X(SETTINGS_KEYS_GO_TO_HOME, "回到首页", "Go to Home", "回到首頁") \
    X(SETTINGS_KEYS_HELP_RETURN_TO_HOME, "回到系统首页。", "Return to Home.", "回到系統首頁。") \
    X(SETTINGS_KEYS_VOLUME_UP, "音量＋", "Volume up", "音量＋") \
    X(SETTINGS_KEYS_HELP_INCREASE_MEDIA_VOLUME, "增加媒体音量。", "Increase media volume.", "增加媒體音量。") \
    X(SETTINGS_KEYS_VOLUME_DOWN, "音量－", "Volume down", "音量－") \
    X(SETTINGS_KEYS_HELP_DECREASE_MEDIA_VOLUME, "降低媒体音量。", "Decrease media volume.", "降低媒體音量。") \
    X(SETTINGS_KEYS_MAXIMUM_VOLUME, "最大音量", "Maximum volume", "最大音量") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MAXIMUM, "设为最大音量。", "Set media volume to maximum.", "設為最大音量。") \
    X(SETTINGS_KEYS_MINIMUM_VOLUME, "最小音量", "Minimum volume", "最小音量") \
    X(SETTINGS_KEYS_HELP_SET_MEDIA_VOLUME_TO_MINIMUM, "设为最小音量。", "Set media volume to minimum.", "設為最小音量。") \
    X(SETTINGS_KEYS_BRIGHTER, "前光调亮", "Brighter", "前光調亮") \
    X(SETTINGS_KEYS_HELP_INCREASE_FRONTLIGHT_BRIGHTNESS, "提高前光亮度。", "Increase frontlight brightness.", "提高前光亮度。") \
    X(SETTINGS_KEYS_DIMMER, "前光调暗", "Dimmer", "前光調暗") \
    X(SETTINGS_KEYS_HELP_DECREASE_FRONTLIGHT_BRIGHTNESS, "降低前光亮度。", "Decrease frontlight brightness.", "降低前光亮度。") \
    X(SETTINGS_KEYS_ENTER_STANDBY, "进入待机", "Enter standby", "進入待機") \
    X(SETTINGS_KEYS_HELP_PUT_THE_DEVICE_INTO_STANDBY, "让设备进入待机。", "Put the device into standby.", "讓裝置進入待機。") \
    X(SETTINGS_KEYS_EXIT_STANDBY, "退出待机", "Exit standby", "退出待機") \
    X(SETTINGS_KEYS_HELP_WAKE_THE_DEVICE_FROM_STANDBY, "退出待机，恢复使用。", "Wake the device from standby.", "退出待機，恢復使用。") \
    X(SETTINGS_KEYS_TOGGLE_MUTE, "静音开关", "Toggle mute", "靜音開關") \
    X(SETTINGS_KEYS_HELP_MUTE_OR_RESTORE_THE_PREVIOUS_VOLUME, "切换静音，关闭静音时恢复原音量。", "Mute or restore the previous volume.", "切換靜音，關閉靜音時恢復原音量。") \
    X(SETTINGS_KEYS_TOGGLE_FRONTLIGHT, "前光开关", "Toggle frontlight", "前光開關") \
    X(SETTINGS_KEYS_HELP_TURN_THE_FRONTLIGHT_OFF_OR_RESTORE_ITS_BRIGHTNESS, "切换前光，开启时恢复原亮度。", "Turn the frontlight off or restore its brightness.", "切換前光，開啟時恢復原亮度。") \
    X(SETTINGS_KEYS_HELP_POWER_OFF_TURN_ON_WITH_THE_POWER_KEY, "关闭设备；再次开机使用电源键。", "Power off; turn on with the power key.", "關閉裝置；再次開機使用電源鍵。") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_PREVIOUS_PAGE_HOLD_TO_REPEAT, "查看上一页，按住可连续翻页。", "Go to the previous page; hold to repeat.", "檢視上一頁，按住可連續翻頁。") \
    X(SETTINGS_KEYS_HELP_GO_TO_THE_NEXT_PAGE_HOLD_TO_REPEAT, "查看下一页，按住可连续翻页。", "Go to the next page; hold to repeat.", "檢視下一頁，按住可連續翻頁。") \
    X(SETTINGS_KEYS_OPEN_AI_APP, "快捷进入AI应用", "Open AI app", "快速開啟 AI 應用程式") \
    X(SETTINGS_KEYS_HELP_OPEN_AI_FROM_HOME_OR_READING, "从首页或阅读页打开 AI 应用。", "Open AI from Home or reading.", "從首頁或閱讀頁開啟 AI 應用程式。") \
    X(SETTINGS_KEYS_HOLD_TO_RECORD, "按住录音", "Hold to record", "按住錄音") \
    X(SETTINGS_KEYS_HELP_HOLD_TO_SPEAK_ON_AN_AI_PAGE_RELEASE_TO_FINISH, "在 AI 页面按住说话，松开结束。", "Hold to speak on an AI page; release to finish.", "在 AI 頁面按住說話，鬆開結束。") \
    X(SETTINGS_KEYS_HELP_SHOW_OR_HIDE_SETTINGS_WHILE_READING_A_BOOK, "在正文中展开或收起阅读设置。", "Show or hide settings while reading a book.", "在正文中展開或收合閱讀設定。") \
    X(SETTINGS_KEYS_STOP_SPEAKING, "打断播报", "Stop speaking", "打斷播報") \
    X(SETTINGS_KEYS_HELP_STOP_ASSISTANT_SPEECH_AND_RETURN_TO_IDLE, "停止助手当前播报，回到待命。", "Stop assistant speech and return to idle.", "停止助手目前播報，回到待命。") \
    X(SETTINGS_KEY_BOOT_KEY, "BOOT键", "BOOT key", "BOOT鍵") \
    X(SETTINGS_KEY_POWER_KEY, "电源键", "Power key", "電源鍵") \
    X(SETTINGS_KEY_VOLUME_UP_KEY, "音量加键", "Volume up key", "音量加鍵") \
    X(SETTINGS_KEY_VOLUME_DOWN_KEY, "音量减键", "Volume down key", "音量減鍵") \
    X(SETTINGS_KEY_BOTTOM_PREVIOUS_KEY, "底部上页键", "Bottom previous key", "底部上頁鍵") \
    X(SETTINGS_KEY_BOTTOM_NEXT_KEY, "底部下页键", "Bottom next key", "底部下頁鍵") \
    X(SETTINGS_KEY_HOME_KEY, "Home键", "Home key", "Home鍵") \
    X(ASSISTANT_TO_DO_LIST, "记录待办", "To-do list", "記錄待辦") \
    X(ASSISTANT_ORGANIZE_IMPORTANT_THINGS_INTO_TASKS, "帮我把重要的事项整理成待办", "Organize important things into tasks", "幫我把重要的事項整理成待辦") \
    X(ASSISTANT_TRAVEL_ASSISTANT, "旅游助手", "Travel assistant", "旅遊助手") \
    X(ASSISTANT_PLAN_FOOD_WEATHER_AND_TRANSPORT, "攻略、美食、天气、交通，一键规划", "Plan food, weather and transport", "攻略、美食、天氣、交通，一鍵規劃") \
    X(ASSISTANT_EXPLORE_THE_WORLD, "探索世界", "Explore the world", "探索世界") \
    X(ASSISTANT_ASK_QUESTIONS_AND_DISCOVER_MORE, "解答各种疑问，探索未知", "Ask questions and discover more", "解答各種疑問，探索未知") \
    X(ASSISTANT_LET_S_CHAT, "陪伴聊天", "Let's chat", "陪伴聊天") \
    X(ASSISTANT_RELAX_SHARE_FEELINGS_AND_PASS_THE_TIME, "放松交流、分享心情、打发时间", "Relax, share feelings and pass the time", "放鬆交流、分享心情、打發時間") \
    X(ASSISTANT_XZ_AI, "小智AI", "XZ AI", "小智AI") \
    X(ASSISTANT_SH_AI, "自架AI", "SH AI", "自架AI") \
    X(ASSISTANT_NE_AI, "网易AI", "NE AI", "網易AI") \
    X(ASSISTANT_BW_AI, "百问AI", "BW AI", "百問AI") \
    X(ASSISTANT_HOLD_TO_TALK, "长\n按\n对\n话", "Hold\nto talk", "長\n按\n對\n話") \
    X(ASSISTANT_HELLO_I_M_YOUR_AI_ASSISTANT, "你好，\n我是你的智能助手", "Hello,\nI'm your AI assistant", "你好，\n我是你的智慧助手") \
    X(ASSISTANT_HOW_CAN_I_HELP_YOU, "有什么可以帮你？", "How can I help you?", "有什麼可以幫你？") \
    X(COMMON_WIFI, "Wi-Fi", "Wi-Fi", "Wi-Fi") \
    X(COMMON_CELLULAR_4G, "4G", "4G", "4G") \
    X(COMMON_VCOM, "VCOM", "VCOM", "VCOM") \
    X(FILES_PARENT, "上级目录", "Parent folder", "上層目錄") \
    X(FILES_NEW_FOLDER, "新建文件夹", "New folder", "新增資料夾") \
    X(FILES_NAME_HINT, "名称", "Name", "名稱") \
    X(FILES_RENAME, "重命名", "Rename", "重新命名") \
    X(FILES_MOVE, "移动", "Move", "移動") \
    X(FILES_MOVE_HERE, "移动到此处", "Move here", "移動到此處") \
    X(FILES_LOADING, "载入中", "Loading", "載入中") \
    X(FILES_SEARCH_HINT, "搜索文件和文件夹", "Search files and folders", "搜尋檔案和資料夾") \
    X(FILES_SEARCH_EMPTY, "未找到匹配的文件或文件夹", "No matching files or folders", "未找到相符的檔案或資料夾") \
    X(FILES_DELETE_SELECTED_CONFIRM_FMT, "确认删除所选的 %d 项？", "Delete the %d selected items?", "確認刪除所選的 %d 項？") \
    X(FILES_MOVE_RESULT_FMT, "已移动 %d 项\n同名跳过 %d 项\n失败 %d 项", "Moved: %d\nSkipped (same name): %d\nFailed: %d", "已移動 %d 項\n同名略過 %d 項\n失敗 %d 項") \
    X(FILES_SORTING, "正在排序，请等待操作结束...", "Sorting. Please wait for the operation to finish...", "正在排序，請等待操作結束...") \
    X(FILES_SORT_TITLE, "排序方式", "Sort by", "排序方式") \
    X(FILES_SORT_NAME, "按名称", "Name", "依名稱") \
    X(FILES_SORT_MODIFIED, "按修改时间（新到旧）", "Modified time (newest first)", "依修改時間（新到舊）") \
    X(FILES_SORT_TYPE, "按类型（扩展名）", "Type (extension)", "依類型（副檔名）") \
    X(FILES_SORT_SIZE_DESC, "按文件大小（从大到小）", "File size (largest first)", "依檔案大小（從大到小）") \
    X(FILES_SORT_SIZE_ASC, "按文件大小（从小到大）", "File size (smallest first)", "依檔案大小（從小到大）") \
    X(FILES_NAME_INVALID, "文件名含无效字符", "File name contains invalid characters", "檔名含無效字元") \
    X(FILES_NAME_TOO_LONG, "文件名超过 246 字节，请缩短名称（中文通常占 3 字节）", "File name exceeds 246 bytes. Shorten it (a Chinese character usually uses 3 bytes).", "檔名超過 246 位元組，請縮短名稱（中文通常佔 3 位元組）") \
    X(WORKBUDDY_TITLE, "WorkBuddy", "WorkBuddy", "WorkBuddy") \
    X(STORE_LANGUAGE_ZH_TW, "繁体中文", "Traditional Chinese", "繁體中文") \
    X(STORE_LANGUAGE_RU, "俄语", "Russian", "俄語") \
    X(XIAOZHI_ACTIVATE_SELF_HOSTED, "请先在自建小智服务器管理页绑定设备", "Bind the device on your Xiaozhi server console first", "請先在自架小智伺服器管理頁綁定裝置") \
    X(SETTINGS_LANG_ZH_TW, "繁体中文", "繁體中文", "繁體中文") \
    X(SETTINGS_LANG_RU_RU, "Русский", "Русский", "Русский") \
    X(SETTINGS_CONV_SAVING_REBOOT, "正在保存，设备将重启…", "Saving. The device will restart…", "正在儲存，裝置將重新啟動…") \
    X(SETTINGS_CONV_XZ_URL_TITLE, "小智服务器地址", "Xiaozhi server address", "小智伺服器位址") \
    X(SETTINGS_CONV_XZ_URL_SECTION_HINT, "服务器地址仅用于小智服务；留空使用小智官方云端。", "The server address applies to Xiaozhi only; leave it empty to use the Xiaozhi cloud.", "伺服器位址僅用於小智服務；留空使用小智官方雲端。") \
    X(SETTINGS_CONV_XZ_URL_HINT, "输入自建服务器地址，示例：http://192.168.1.10:8003/xiaozhi/ota/；留空使用小智官方云端。点击勾选键后确认。", "Enter your self-hosted server address, e.g. http://192.168.1.10:8003/xiaozhi/ota/ — leave empty for the Xiaozhi cloud. Tap the checkmark to review.", "輸入自架伺服器位址，範例：http://192.168.1.10:8003/xiaozhi/ota/；留空使用小智官方雲端。點選勾選鍵後確認。") \
    X(SETTINGS_CONV_XZ_URL_INVALID, "地址无效：须以 http:// 或 https:// 开头且包含主机", "Invalid address: it must start with http:// or https:// and include a host", "位址無效：須以 http:// 或 https:// 開頭且包含主機") \
    X(SETTINGS_CONV_XZ_URL_CONFIRM_FMT, "保存后设备将重启并连接：\n%s\n是否继续？", "The device will restart and connect to:\n%s\nContinue?", "儲存後裝置將重新啟動並連線：\n%s\n是否繼續？") \
    X(SETTINGS_CONV_XZ_URL_CONFIRM, "确认保存", "Save", "確認儲存") \
    X(SETTINGS_CONV_SH_URL_TITLE, "自架服务器地址", "Self-hosted server address", "自架伺服器位址") \
    X(SETTINGS_CONV_SH_URL_SECTION_HINT, "服务器地址用于小智自架服务；分人记忆等扩展功能需要自架服务器。", "The address is used by Xiaozhi Self-hosted; per-person memory and other extensions need your own server.", "伺服器位址用於小智自架服務；分人記憶等擴充功能需要自架伺服器。") \
    X(SETTINGS_CONV_SH_URL_HINT, "输入自建服务器地址，示例：http://192.168.1.10:8003/xiaozhi/ota/。留空表示未设置。点击勾选键后确认。", "Enter your self-hosted server address, e.g. http://192.168.1.10:8003/xiaozhi/ota/. Leave empty if not set. Tap the checkmark to review.", "輸入自架伺服器位址，範例：http://192.168.1.10:8003/xiaozhi/ota/。留空表示未設定。點選勾選鍵後確認。") \
    X(OTA_SD_CONFIRM_VER_FMT, "SD 固件升级\n当前 %s，SD %s\n是否升级？", "SD firmware\nCurrent %s, SD %s\nUpgrade?", "SD 韌體升級\n目前 %s，SD %s\n是否升級？") \
    X(OTA_MANUAL_CONFIRM_FMT, "收到网络升级请求\n当前 %s\n是否升级？", "Network upgrade requested\nCurrent %s\nUpgrade?", "收到網路升級請求\n目前 %s\n是否升級？") \
    X(OTA_MANUAL_CONFIRM_VER_FMT, "收到网络升级请求\n当前 %s，新版 %s\n是否升级？", "Network upgrade requested\nCurrent %s, new %s\nUpgrade?", "收到網路升級請求\n目前 %s，新版 %s\n是否升級？") \
    X(OTA_MANUAL_AUTO_FMT, "收到网络升级请求\n%d 秒后自动升级\n可按取消", "Network upgrade requested\nAuto-upgrade in %d s\nTap Cancel to stop", "收到網路升級請求\n%d 秒後自動升級\n可按取消") \
    X(OTA_MANUAL_AUTO_VER_FMT, "收到网络升级请求\n当前 %s，新版 %s\n%d 秒后自动升级，可按取消", "Network upgrade requested\nCurrent %s, new %s\nAuto-upgrade in %d s, tap Cancel to stop", "收到網路升級請求\n目前 %s，新版 %s\n%d 秒後自動升級，可按取消") \
    X(OTA_CONFIRM_SETTING, "升级前确认", "Confirm before upgrade", "升級前確認") \
    X(TASK_SERVICE_NOT_CONFIGURED, "未配置清单服务", "Checklist service not configured", "尚未設定清單服務") \
    X(IME_MODE_ZHUYIN, "注音", "ZY", "注音") \
    X(IME_MODE_PINYIN, "拼音", "PY", "拼音") \
    X(IME_MODE_ENGLISH, "英文", "EN", "英文") \
    X(IME_CLEAR_KEY, "清除", "Clear", "清除") \
    X(ZHUYIN_TOO_LONG, "注音过长，请先选择候选词", "Too many syllables. Select a candidate first.", "注音過長，請先選擇候選詞") \
    X(CLOUD_LOCAL_REMOVED_N_FMT, "已删除 %d 个本地文件", "Deleted %d local files", "已刪除 %d 個本機檔案") \
    X(CLOUD_NOT_DOWNLOADED, "尚未下载", "Not downloaded yet", "尚未下載") \
    X(CLOUD_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗") \
    X(CLOUD_SELECT_FIRST, "请先选择", "Select items first", "請先選擇") \
    X(CLOUD_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d") \
    X(CLOUD_SERVICE_NOT_CONFIGURED, "尚未配置服务器地址", "Server address not configured", "尚未設定伺服器位址")

// 构建时导出，网页及协议文案不进入固件运行时语言指针表。
#define LANG_EXTERNAL_LITERAL_LIST(X) \
    X(SD_UPLOAD_CONVERSION_HINT_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the tools at %s, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the appropriate tools, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过此网站 %s 的工具转换后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过转换工具处理后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(VISION_PHOTO_UPLOAD_FAILED, "Photo upload failed / 照片上传失败，请重试") \
    X(VISION_SERVICE_NOT_CONFIGURED, "Vision service is not configured / 未配置视觉服务") \
    X(VISION_CAMERA_CAPTURE_UNAVAILABLE_RETRY, "Camera capture unavailable: retry / 无法拍摄，请重试") \
    X(VISION_NETWORK_IS_UNAVAILABLE, "Network is unavailable / 网络不可用，请重试") \
    X(VISION_CANNOT_CONNECT_TO_VISION_SERVICE, "Cannot connect to vision service / 无法连接视觉服务") \
    X(VISION_HTTP_ERROR, "Vision service HTTP error / 视觉服务 HTTP 错误: ") \
    X(VISION_RESPONSE_TOO_LARGE, "Vision response is too large / 视觉识别结果过长") \
    X(VISION_RESPONSE_FAILED, "Vision response failed / 未能获取视觉识别结果，请重试") \
    X(VISION_REQUEST_FAILED, "Vision request failed / 视觉请求失败，请重试") \
    X(MCP_TOOL_GET_DEVICE_STATUS, "Get the current device status, including audio, screen, battery and network.\n查询当前设备状态，包括音频、屏幕、电池和网络。") \
    X(MCP_TOOL_SET_SPEAKER_VOLUME, "Set speaker volume. Query device status first if the current volume is unknown.\n设置扬声器音量；当前音量未知时先查询设备状态。") \
    X(MCP_TOOL_SET_SCREEN_BRIGHTNESS, "Set screen brightness.\n设置屏幕亮度。") \
    X(MCP_TOOL_TAKE_PHOTO, "Take a photo and explain it when asked to see or identify something.\n拍照并识别画面，适用于查看或辨认眼前事物。") \
    X(MCP_TOOL_GET_SYSTEM_INFORMATION, "Get system information.\n获取系统信息。") \
    X(MCP_TOOL_REBOOT_THE_SYSTEM, "Reboot the system.\n重启设备。") \
    X(MCP_TOOL_DOWNLOAD_AND_INSTALL_FIRMWARE_THEN_REBOOT, "Download and install firmware, then reboot.\n下载并安装固件，完成后重启。") \
    X(MCP_ERROR_INVALID_TOOL_ARGUMENTS, "工具参数无效，请检查请求。Invalid tool arguments.") \
    X(MCP_ERROR_TOOL_EXECUTION_FAILED_PLEASE_RETRY, "工具执行失败，请重试。Tool execution failed. Please retry.") \
    X(SD_UPLOAD_CONVERSION_HINT_TW, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過此網站 %s 的工具轉換後再上傳到 SD 對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_TW, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過轉換工具處理後再上傳到 SD 對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
    X(MCP_TOOL_CHECKLIST_ADD, "Add a todo item to the daily checklist. Use when the user asks to add, create or remember a task, todo or reminder item. plan_date format YYYY-MM-DD and plan_time format HH:MM; leave empty when not specified. When plan_time is given the item becomes a calendar event; end_time format HH:MM optionally sets the event end time. Events are view-only on the device and cannot be completed or deleted.\n新增待辦事項到每日清單。當使用者要求新增、建立或記下待辦事項時使用。plan_date 格式 YYYY-MM-DD、plan_time 格式 HH:MM，未指定時留空。有 plan_time 時建立行事曆行程；end_time 格式 HH:MM，可指定行程結束時間。行程在裝置上僅供檢視，不可完成或刪除。") \
    X(MCP_TOOL_CHECKLIST_LIST, "List the daily checklist items with their ids, titles, dates and status. Call this first when you need an item id to complete or delete.\n列出每日清單項目，包含 id、標題、日期與狀態。需要項目 id 來完成或刪除時，先呼叫這個工具。") \
    X(MCP_TOOL_CHECKLIST_COMPLETE, "Mark a daily checklist item as completed by its id. Get the id from self.checklist.list first if unknown.\n依 id 將每日清單項目標記為完成。id 不明時先用 self.checklist.list 查詢。") \
    X(MCP_TOOL_CHECKLIST_DELETE, "Delete a daily checklist item by its id. Get the id from self.checklist.list first if unknown.\n依 id 刪除每日清單項目。id 不明時先用 self.checklist.list 查詢。") \


// X(name, zh, en, tw)
#define LANG_WEB_STRING_LIST(X) \
    X(WEB_FILEMAN_CLOUDZAO_FILE_MANAGER, "CloudZao文件管理", "CloudZao File Manager", "CloudZao檔案管理") \
    X(WEB_FILEMAN_SWITCH_THEME, "切换外观", "Switch theme", "切換外觀") \
    X(WEB_FILEMAN_READING_SD_CARD_STATUS, "正在读取 SD 卡状态…", "Reading SD card status...", "正在讀取 SD 卡狀態…") \
    X(WEB_FILEMAN_UPLOAD_FILES_TO_THEIR_DESIGNATED_FOLDERS, "需注意上传的文件需放在指定目录下", "Upload files to their designated folders", "需注意上傳的檔案需放在指定目錄下") \
    X(WEB_FILEMAN_FONTS_TO_CONVERT, "待转换字体", "Fonts to convert", "待轉換字型") \
    X(WEB_FILEMAN_BOOKS, "书籍", "Books", "書籍") \
    X(WEB_FILEMAN_WALLPAPERS, "壁纸", "Wallpapers", "桌布") \
    X(WEB_FILEMAN_FONTS, "字体", "Fonts", "字型") \
    X(WEB_FILEMAN_AUTO_SORT, "自动分类", "Auto-sort", "自動分類") \
    X(WEB_FILEMAN_DETECT_FILE_TYPES_AND_UPLOAD_THEM_TO_THEIR_DESIGNATED_FOLDERS, "开启后自动识别文件后缀，上传时自动保存到对应目录", "Detect file types and upload them to their designated folders.", "開啟後自動識別檔案字尾，上傳時自動儲存到對應目錄") \
    X(WEB_FILEMAN_SELECTED_0, "已选 0 项", "Selected 0", "已選 0 項") \
    X(WEB_FILEMAN_FILE_NAME_CONTAINS_INVALID_CHARACTERS, "文件名含无效字符", "File name contains invalid characters", "檔名含無效字元") \
    X(WEB_FILEMAN_FILE_NAME_EXCEEDS_246_BYTES_SHORTEN_IT_A_CHINESE_CHARACTER_USUALL, "文件名超过 246 字节，请缩短名称（中文通常占 3 字节）", "File name exceeds 246 bytes. Shorten it (a Chinese character usually uses 3 bytes).", "檔名超過 246 位元組，請縮短名稱（中文通常佔 3 位元組）") \
    X(WEB_FILEMAN_SAVE_PATH_IS_TOO_LONG_CHOOSE_A_FOLDER_CLOSER_TO_THE_ROOT, "保存路径过长，请选择更浅的目录", "Save path is too long. Choose a folder closer to the root.", "儲存路徑過長，請選擇更淺的目錄") \
    X(WEB_FILEMAN_OPERATION_INCOMPLETE, "操作未完成", "Operation incomplete", "操作未完成") \
    X(WEB_FILEMAN_RELOAD, "重新加载", "Reload", "重新載入") \
    X(WEB_FILEMAN_ROOT_FOLDER, "根目录", "Root folder", "根目錄") \
    X(WEB_FILEMAN_UPLOAD_FILES, "上传文件", "Upload files", "上傳檔案") \
    X(WEB_FILEMAN_NEW_FOLDER, "新建文件夹", "New folder", "新增資料夾") \
    X(WEB_FILEMAN_FOLDER_NAME, "文件夹名称", "Folder name", "資料夾名稱") \
    X(WEB_FILEMAN_FOLDER, "文件夹", "Folder", "資料夾") \
    X(WEB_FILEMAN_CREATE, "创建", "Create", "建立") \
    X(WEB_FILEMAN_DOWNLOAD, "下载", "Download", "下載") \
    X(WEB_FILEMAN_RENAME, "重命名", "Rename", "重新命名") \
    X(WEB_FILEMAN_MOVE_HERE, "移动到此处", "Move here", "移動到此處") \
    X(WEB_FILEMAN_MOVE_TO, "移动到", "Move to", "移動到") \
    X(WEB_FILEMAN_MOVE, "移动", "Move", "移動") \
    X(WEB_FILEMAN_LOADING, "载入中", "Loading", "載入中") \
    X(WEB_FILEMAN_CANNOT_READ_FOLDER, "无法读取目录", "Cannot read folder", "無法讀取目錄") \
    X(WEB_FILEMAN_PARENT_FOLDER, "上级目录", "Parent folder", "上級目錄") \
    X(WEB_FILEMAN_SAVE_TO, "保存到：", "Save to: ", "儲存到：") \
    X(WEB_FILEMAN_SAVE_TO_2, "保存到", "Save to", "儲存到") \
    X(WEB_FILEMAN_CHOOSE_FILES, "选择文件", "Choose files", "選擇檔案") \
    X(WEB_FILEMAN_NO_MORE_FOLDERS, "已到底~", "No more folders", "已到底~") \
    X(WEB_FILEMAN_OPERATION_FAILED_REFRESH_TO_CHECK_THEN_RETRY, "操作失败，请刷新确认后重试", "Operation failed. Refresh to check, then retry.", "操作失敗，請重新整理確認後重試") \
    X(WEB_FILEMAN_WAIT_FOR_THE_UPLOAD_TO_FINISH_BEFORE_DOWNLOADING, "上传期间暂不支持下载，请完成后重试", "Wait for the upload to finish before downloading.", "上傳期間暫不支援下載，請完成後重試") \
    X(WEB_FILEMAN_SELECTED, "已选 ", "Selected ", "已選 ") \
    X(WEB_FILEMAN_ITEMS, " 项", " items", " 項") \
    X(WEB_FILEMAN_THIS_FOLDER_IS_EMPTY, "当前为空目录", "This folder is empty", "目前為空目錄") \
    X(WEB_FILEMAN_SD_CARD_FREE, "SD 卡剩余 ", "SD card free: ", "SD 卡剩餘 ") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_REFRESH, "未检测到 SD 卡，请插卡后刷新", "No SD card. Insert one and refresh.", "未偵測到 SD 卡，請插卡後重新整理") \
    X(WEB_FILEMAN_CANNOT_READ_SD_CARD_STATUS, "SD 卡状态读取失败：", "Cannot read SD card status: ", "SD 卡狀態讀取失敗：") \
    X(WEB_FILEMAN_TRY_AGAIN, "请重试", "Try again", "請重試") \
    X(WEB_FILEMAN_CANNOT_LOAD_FOLDER_REFRESH_TO_RETRY, "目录未能加载，请刷新重试", "Cannot load folder. Refresh to retry.", "目錄未能載入，請重新整理重試") \
    X(WEB_FILEMAN_FOLDERS, " 个文件夹，", " folders, ", " 個資料夾，") \
    X(WEB_FILEMAN_FILES, " 个文件", " files", " 個檔案") \
    X(WEB_FILEMAN_SHOWING_THE_FIRST, "只列出前 ", "Showing the first ", "只列出前 ") \
    X(WEB_FILEMAN_SAVING_ON_DEVICE, "设备保存中", "Saving on device", "裝置儲存中") \
    X(WEB_FILEMAN_COMPLETED, "已完成", "Completed", "已完成") \
    X(WEB_FILEMAN_CANCELLED, "已取消", "Cancelled", "已取消") \
    X(WEB_FILEMAN_FAILED, "失败", "Failed", "失敗") \
    X(WEB_FILEMAN_NAME_CONFLICTS, "同名文件 · ", "Name conflicts · ", "同名檔案 · ") \
    X(WEB_FILEMAN_UPLOAD_HISTORY, "上传记录 ", "Upload history ", "上傳紀錄 ") \
    X(WEB_FILEMAN_COMPLETED_2, "完成 ", "Completed ", "完成 ") \
    X(WEB_FILEMAN_FAILED_2, " · 失败 ", " · Failed ", " · 失敗 ") \
    X(WEB_FILEMAN_CANCELLED_2, " · 取消 ", " · Cancelled ", " · 取消 ") \
    X(WEB_FILEMAN_CANCEL_REMAINING_UPLOADS, "取消剩余上传", "Cancel remaining uploads", "取消剩餘上傳") \
    X(WEB_FILEMAN_CLEAR_HISTORY, "清除记录", "Clear history", "清除紀錄") \
    X(WEB_FILEMAN_THE_CURRENT_FILE_IS_BEING_SAVED_AND_CANNOT_BE_CANCELLED_QUEUED_UP, "当前文件正在设备保存，无法取消；可取消后续等待任务。", "The current file is being saved and cannot be cancelled. Queued uploads can be cancelled.", "目前檔案正在裝置儲存，無法取消；可取消後續等待任務。") \
    X(WEB_FILEMAN_FILES_UPLOAD_AND_SAVE_IN_ORDER_KEEP_THIS_PAGE_IN_THE_FOREGROUND, "依次上传并保存，传输期间请保持页面在前台。", "Files upload and save in order. Keep this page in the foreground.", "依次上傳並儲存，傳輸期間請保持頁面在前景。") \
    X(WEB_FILEMAN_DEVICE_PROGRESS_UNAVAILABLE_RETRYING, "设备进度暂不可用，正在重试…", "Device progress unavailable. Retrying...", "裝置進度暫不可用，正在重試…") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED_TRY_AGAIN, "容量校验失败，请重试", "Capacity check failed. Try again.", "容量驗證失敗，請重試") \
    X(WEB_FILEMAN_UPLOADING, "上传中", "Uploading", "上傳中") \
    X(WEB_FILEMAN_UPLOAD_FAILED, "上传失败", "Upload failed", "上傳失敗") \
    X(WEB_FILEMAN_CAPACITY_CHECK_TIMED_OUT_CONNECT_TO_THE_DEVICE_HOTSPOT_OR_THE_WI, "容量检查超时，请确认已连接设备热点或传输页所示 WIFI 后重试", "Capacity check timed out. Connect to the device hotspot or the Wi-Fi shown on the transfer page and retry.", "容量檢查逾時，請確認已連線裝置熱點或傳輸頁所示 WIFI 後重試") \
    X(WEB_FILEMAN_CANNOT_CONNECT_TO_THE_DEVICE_CONNECT_TO_ITS_HOTSPOT_OR_THE_WI_FI, "无法连接设备，请确认已连接设备热点或传输页所示 WIFI 后重试", "Cannot connect to the device. Connect to its hotspot or the Wi-Fi shown on the transfer page and retry.", "無法連線裝置，請確認已連線裝置熱點或傳輸頁所示 WIFI 後重試") \
    X(WEB_FILEMAN_NO_SD_CARD_INSERT_ONE_AND_RETRY, "未检测到 SD 卡，请插卡后重试", "No SD card. Insert one and retry.", "未偵測到 SD 卡，請插卡後重試") \
    X(WEB_FILEMAN_CANNOT_READ_FREE_SPACE_TRY_AGAIN, "剩余容量读取失败，请重试", "Cannot read free space. Try again.", "剩餘容量讀取失敗，請重試") \
    X(WEB_FILEMAN_NOT_ENOUGH_SD_CARD_SPACE_NSELECTED_FILES, "SD 卡空间不足\\n所选文件：", "Not enough SD card space\\nSelected files: ", "SD 卡空間不足\\n所選檔案：") \
    X(WEB_FILEMAN_RESERVED_FOR_QUEUE, "，队列预留：", ", reserved for queue: ", "，佇列預留：") \
    X(WEB_FILEMAN_FREE, "，剩余：", ", free: ", "，剩餘：") \
    X(WEB_FILEMAN_UPLOAD_HAS_NOT_STARTED_SELECT_FEWER_FILES_OR_FREE_UP_SPACE, "。本次未开始上传，请减少文件或清理空间。", ". Upload has not started. Select fewer files or free up space.", "。本次未開始上傳，請減少檔案或清理空間。") \
    X(WEB_FILEMAN_UPLOAD_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH_THE, "上传超时，保存结果未知，请重新连接后刷新目录确认", "Upload timed out. Save result is unknown. Reconnect and refresh the folder to check.", "上傳逾時，儲存結果未知，請重新連線後重新整理目錄確認") \
    X(WEB_FILEMAN_UPLOAD_DISCONNECTED_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "上传连接中断，保存结果未知，请重新连接后刷新目录确认", "Upload disconnected. Save result is unknown. Reconnect and refresh the folder to check.", "上傳連線中斷，儲存結果未知，請重新連線後重新整理目錄確認") \
    X(WEB_FILEMAN_CANNOT_START_UPLOAD, "无法开始上传", "Cannot start upload", "無法開始上傳") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_PROGRESS, "设备上传进度数据无效", "Invalid device upload progress", "裝置上傳進度資料無效") \
    X(WEB_FILEMAN_INVALID_DEVICE_UPLOAD_CHUNK, "设备上传分块无效", "Invalid device upload chunk", "裝置上傳分塊無效") \
    X(WEB_FILEMAN_HEARTBEAT_TIMED_OUT_SAVE_RESULT_IS_UNKNOWN_RECONNECT_AND_REFRESH, "心跳超时，保存结果未知，请重新连接后刷新目录确认", "Heartbeat timed out. Save result is unknown. Reconnect and refresh the folder to check.", "心跳逾時，儲存結果未知，請重新連線後重新整理目錄確認") \
    X(WEB_FILEMAN_INVALID_DEVICE_RESPONSE_REFRESH_THE_FOLDER_TO_CHECK_THE_RESULT, "设备响应无效，请刷新目录确认结果", "Invalid device response. Refresh the folder to check the result.", "裝置回應無效，請重新整理目錄確認結果") \
    X(WEB_FILEMAN_UPLOAD_CONNECTION_FAILED_CHECK_THE_HOTSPOT_CONNECTION_AND_RETRY, "上传连接失败，请检查热点连接后重试", "Upload connection failed. Check the hotspot connection and retry.", "上傳連線失敗，請檢查熱點連線後重試") \
    X(WEB_FILEMAN_SKIP_THIS_FILE_OR_CANCEL_AND_SHORTEN_ITS_NAME, "，请跳过或取消后缩短文件名。", ". Skip this file, or cancel and shorten its name.", "，請略過或取消後縮短檔名。") \
    X(WEB_FILEMAN_KEEP_BOTH, "保留两份", "Keep both", "保留兩份") \
    X(WEB_FILEMAN_NEW_FILE_WILL_BE_SAVED_AS, "新文件将保存为 ", "New file will be saved as ", "新檔案將儲存為 ") \
    X(WEB_FILEMAN_REPLACE_ORIGINAL, "替换原文件", "Replace original", "替換原檔案") \
    X(WEB_FILEMAN_REPLACE_THE_ORIGINAL_AFTER_THE_NEW_FILE_IS_SAVED_SUCCESSFULLY, "新文件保存成功后替换原文件", "Replace the original after the new file is saved successfully", "新檔案儲存成功後替換原檔案") \
    X(WEB_FILEMAN_SKIP_FILE, "跳过此文件", "Skip file", "略過此檔案") \
    X(WEB_FILEMAN_KEEP_THE_ORIGINAL_ON_THE_DEVICE_AND_SKIP_THIS_UPLOAD, "保留设备上的原文件，不上传此文件", "Keep the original on the device and skip this upload", "保留裝置上的原檔案，不上傳此檔案") \
    X(WEB_FILEMAN_HOW_TO_HANDLE_NAME_CONFLICTS, "同名文件处理方式", "How to handle name conflicts", "同名檔案處理方式") \
    X(WEB_FILEMAN_COLLAPSE_NAME_CONFLICTS, "收起同名文件处理", "Collapse name conflicts", "收合同名檔案處理") \
    X(WEB_FILEMAN_NAME_CONFLICTS_2, "同名文件 ", "Name conflicts ", "同名檔案 ") \
    X(WEB_FILEMAN_PENDING, "待处理 ", "Pending ", "待處理 ") \
    X(WEB_FILEMAN_AN_ITEM_WITH_THIS_NAME_ALREADY_EXISTS_HERE, "此位置已有同名项目 · ", "An item with this name already exists here · ", "此位置已有同名項目 · ") \
    X(WEB_FILEMAN_ALSO_APPLY_TO_THE_REMAINING, "也应用于其余 ", "Also apply to the remaining ", "也套用於其餘 ") \
    X(WEB_FILEMAN_CONFLICTING_FILES, " 个同名文件", " conflicting files", " 個同名檔案") \
    X(WEB_FILEMAN_CANCEL_THIS_BATCH, "取消本次添加", "Cancel this batch", "取消本次新增") \
    X(WEB_FILEMAN_CONTINUE, "继续", "Continue", "繼續") \
    X(WEB_FILEMAN_FINISH_THE_CURRENT_OPERATION_FIRST, "请先完成当前操作", "Finish the current operation first.", "請先完成目前操作") \
    X(WEB_FILEMAN_UNSUPPORTED_FILE_TYPE_CANNOT_AUTO_SORT_THIS_FILE, "文件类型不支持，此文件无法进行分类", "Unsupported file type. Cannot auto-sort this file.", "檔案型別不支援，此檔案無法進行分類") \
    X(WEB_FILEMAN_CAPACITY_CHECK_FAILED, "容量校验失败", "Capacity check failed", "容量驗證失敗") \
    X(WEB_FILEMAN_FOLDER_LISTING_IS_INCOMPLETE_CHOOSE_ANOTHER_FOLDER_AND_RETRY, "目录列表不完整，请更换目录后重试", "Folder listing is incomplete. Choose another folder and retry.", "目錄清單不完整，請更換目錄後重試") \
    X(WEB_FILEMAN_FINISH_CHOOSING_FILES_OR_RESOLVING_NAME_CONFLICTS_FIRST, "请先完成文件选择或冲突处理", "Finish choosing files or resolving name conflicts first.", "請先完成檔案選擇或衝突處理") \
    X(WEB_FILEMAN_DELETE, "删除 ", "Delete ", "刪除 ") \
    X(WEB_FILEMAN_ITEMS_2, " 项？", " items?", " 項？") \
    X(WEB_FILEMAN_DESELECT, "取消选中 ", "Deselect ", "取消選取 ") \
    X(WEB_FILEMAN_FOLDERS_AND_ALL_THEIR_CONTENTS_WILL_BE_PERMANENTLY_DELETED_IF_DEL, "文件夹及全部子项将一并删除，无法恢复。中途失败时，已删除内容无法撤销。", "Folders and all their contents will be permanently deleted. If deletion fails partway through, deleted items cannot be restored.", "資料夾及全部子項目將一併刪除，無法復原。中途失敗時，已刪除內容無法復原。") \
    X(WEB_FILEMAN_DELETING, "正在删除", "Deleting", "正在刪除") \
    X(WEB_FILEMAN_PROCESSING_SELECTED_ITEM, "处理所选项目 ", "Processing selected item ", "處理所選項目 ") \
    X(WEB_FILEMAN_KEEP_THIS_PAGE_IN_THE_FOREGROUND_AND_STAY_CONNECTED_DURING_DELETI, "请保持页面在前台，删除期间请勿断开设备。", "Keep this page in the foreground and stay connected during deletion.", "請保持頁面在前景，刪除期間請勿中斷裝置連線。") \
    X(WEB_FILEMAN_SOME_ITEMS_WERE_NOT_DELETED, "部分项目未删除", "Some items were not deleted", "部分項目未刪除") \
    X(WEB_FILEMAN_OPERATION_FAILED, "操作失败", "Operation failed", "操作失敗") \
    X(WEB_FILEMAN_THE_RESULT_IS_UNKNOWN_REFRESH_TO_CHECK, "。当前操作结果未知，请刷新确认。", ". The result is unknown. Refresh to check.", "。目前操作結果未知，請重新整理確認。") \
    X(WEB_FILEMAN_DELETION_INCOMPLETE, "删除未全部完成", "Deletion incomplete", "刪除未全部完成") \
    X(WEB_FILEMAN_DELETION_COMPLETE, "删除完成", "Deletion complete", "刪除完成") \
    X(WEB_FILEMAN_DELETED, "已删除 ", "Deleted ", "已刪除 ") \
    X(WEB_FILEMAN_FILES_OR_FOLDERS_PROCESSED, " 个文件或文件夹，已处理 ", " files or folders; processed ", " 個檔案或資料夾，已處理 ") \
    X(WEB_FILEMAN_OK, "确定", "OK", "確定") \
    X(WEB_FILEMAN_REFRESH, "刷新", "Refresh", "重新整理") \
    X(WEB_FILEMAN_NEW, "新建", "New", "新增") \
    X(WEB_FILEMAN_RETRY, "重试", "Retry", "重試") \
    X(WEB_FILEMAN_UPLOAD, "上传", "Upload", "上傳") \
    X(WEB_FILEMAN_DELETE_2, "删除", "Delete", "刪除") \
    X(WEB_FILEMAN_CANCEL, "取消", "Cancel", "取消") \
    X(WEB_FILEMAN_TEXT, "。", ".", "。") \


static const WeatherPhenom kPhenoms[] = {
    {.code = "00", .zh = "晴", .en_day = "Sunny", .ru = "Ясно", .en_night = "Clear", .tw = "晴"},
    {.code = "01", .zh = "多云", .en_day = "Cloudy", .ru = "Облачно", .en_night = "Cloudy", .tw = "多雲"},
    {.code = "02", .zh = "阴", .en_day = "Overcast", .ru = "Пасмурно", .en_night = "Overcast", .tw = "陰"},
    {.code = "03", .zh = "阵雨", .en_day = "Shower", .ru = "Ливень", .en_night = "Shower", .tw = "陣雨"},
    {.code = "04", .zh = "雷阵雨", .en_day = "Thundershower", .ru = "Грозовой ливень", .en_night = "Thundershower", .tw = "雷陣雨"},
    {.code = "05", .zh = "雷阵雨伴有冰雹", .en_day = "Thundershower with hail", .ru = "Гроза с градом", .en_night = "Thundershower with hail", .tw = "雷陣雨伴有冰雹"},
    {.code = "06", .zh = "雨夹雪", .en_day = "Sleet", .ru = "Мокрый снег", .en_night = "Sleet", .tw = "雨夾雪"},
    {.code = "07", .zh = "小雨", .en_day = "Light rain", .ru = "Небольшой дождь", .en_night = "Light rain", .tw = "小雨"},
    {.code = "08", .zh = "中雨", .en_day = "Moderate rain", .ru = "Умеренный дождь", .en_night = "Moderate rain", .tw = "中雨"},
    {.code = "09", .zh = "大雨", .en_day = "Heavy rain", .ru = "Сильный дождь", .en_night = "Heavy rain", .tw = "大雨"},
    {.code = "10", .zh = "暴雨", .en_day = "Storm", .ru = "Ливень", .en_night = "Storm", .tw = "暴雨"},
    {.code = "11", .zh = "大暴雨", .en_day = "Heavy storm", .ru = "Сильный ливень", .en_night = "Heavy storm", .tw = "大暴雨"},
    {.code = "12", .zh = "特大暴雨", .en_day = "Severe storm", .ru = "Очень сильный ливень", .en_night = "Severe storm", .tw = "特大暴雨"},
    {.code = "13", .zh = "阵雪", .en_day = "Snow flurry", .ru = "Кратковременный снег", .en_night = "Snow flurry", .tw = "陣雪"},
    {.code = "14", .zh = "小雪", .en_day = "Light snow", .ru = "Небольшой снег", .en_night = "Light snow", .tw = "小雪"},
    {.code = "15", .zh = "中雪", .en_day = "Moderate snow", .ru = "Умеренный снег", .en_night = "Moderate snow", .tw = "中雪"},
    {.code = "16", .zh = "大雪", .en_day = "Heavy snow", .ru = "Сильный снег", .en_night = "Heavy snow", .tw = "大雪"},
    {.code = "17", .zh = "暴雪", .en_day = "Snowstorm", .ru = "Метель", .en_night = "Snowstorm", .tw = "暴雪"},
    {.code = "18", .zh = "雾", .en_day = "Fog", .ru = "Туман", .en_night = "Fog", .tw = "霧"},
    {.code = "19", .zh = "冻雨", .en_day = "Ice rain", .ru = "Ледяной дождь", .en_night = "Ice rain", .tw = "凍雨"},
    {.code = "20", .zh = "沙尘暴", .en_day = "Duststorm", .ru = "Пыльная буря", .en_night = "Duststorm", .tw = "沙塵暴"},
    {.code = "21", .zh = "小到中雨", .en_day = "Light to moderate rain", .ru = "Небольшой или умеренный дождь", .en_night = "Light to moderate rain", .tw = "小到中雨"},
    {.code = "22", .zh = "中到大雨", .en_day = "Moderate to heavy rain", .ru = "Умеренный или сильный дождь", .en_night = "Moderate to heavy rain", .tw = "中到大雨"},
    {.code = "23", .zh = "大到暴雨", .en_day = "Heavy rain to storm", .ru = "Сильный дождь или ливень", .en_night = "Heavy rain to storm", .tw = "大到暴雨"},
    {.code = "24", .zh = "暴雨到大暴雨", .en_day = "Storm to heavy storm", .ru = "Ливень или сильный ливень", .en_night = "Storm to heavy storm", .tw = "暴雨到大暴雨"},
    {.code = "25", .zh = "大暴雨到特大暴雨", .en_day = "Heavy to severe storm", .ru = "Сильный или очень сильный ливень", .en_night = "Heavy to severe storm", .tw = "大暴雨到特大暴雨"},
    {.code = "26", .zh = "小到中雪", .en_day = "Light to moderate snow", .ru = "Небольшой или умеренный снег", .en_night = "Light to moderate snow", .tw = "小到中雪"},
    {.code = "27", .zh = "中到大雪", .en_day = "Moderate to heavy snow", .ru = "Умеренный или сильный снег", .en_night = "Moderate to heavy snow", .tw = "中到大雪"},
    {.code = "28", .zh = "大到暴雪", .en_day = "Heavy snow to snowstorm", .ru = "Сильный снег или метель", .en_night = "Heavy snow to snowstorm", .tw = "大到暴雪"},
    {.code = "29", .zh = "浮尘", .en_day = "Dust", .ru = "Пыль", .en_night = "Dust", .tw = "浮塵"},
    {.code = "30", .zh = "扬沙", .en_day = "Sand", .ru = "Песок", .en_night = "Sand", .tw = "揚沙"},
    {.code = "31", .zh = "强沙尘暴", .en_day = "Sandstorm", .ru = "Песчаная буря", .en_night = "Sandstorm", .tw = "強沙塵暴"},
    {.code = "32", .zh = "浓雾", .en_day = "Dense fog", .ru = "Густой туман", .en_night = "Dense fog", .tw = "濃霧"},
    {.code = "33", .zh = "龙卷风", .en_day = "Tornado", .ru = "Торнадо", .en_night = "Tornado", .tw = "龍捲風"},
    {.code = "34", .zh = "弱高吹雪", .en_day = "Weak high blow snow", .ru = "Позёмок", .en_night = "Weak high blow snow", .tw = "弱高吹雪"},
    {.code = "35", .zh = "轻雾", .en_day = "Mist", .ru = "Дымка", .en_night = "Mist", .tw = "輕霧"},
    {.code = "49", .zh = "强浓雾", .en_day = "Heavy dense fog", .ru = "Очень густой туман", .en_night = "Heavy dense fog", .tw = "強濃霧"},
    {.code = "53", .zh = "霾", .en_day = "Haze", .ru = "Смог", .en_night = "Haze", .tw = "霾"},
    {.code = "54", .zh = "中度霾", .en_day = "Moderate haze", .ru = "Умеренный смог", .en_night = "Moderate haze", .tw = "中度霾"},
    {.code = "55", .zh = "重度霾", .en_day = "Severe haze", .ru = "Сильный смог", .en_night = "Severe haze", .tw = "重度霾"},
    {.code = "56", .zh = "严重霾", .en_day = "Hazardous haze", .ru = "Опасный смог", .en_night = "Hazardous haze", .tw = "嚴重霾"},
    {.code = "57", .zh = "大雾", .en_day = "Heavy fog", .ru = "Сильный туман", .en_night = "Heavy fog", .tw = "大霧"},
    {.code = "58", .zh = "特强浓雾", .en_day = "Extra-heavy dense fog", .ru = "Чрезвычайно густой туман", .en_night = "Extra-heavy dense fog", .tw = "特強濃霧"},
    {.code = "301", .zh = "雨", .en_day = "Rain", .ru = "Дождь", .en_night = "Rain", .tw = "雨"},
    {.code = "302", .zh = "雪", .en_day = "Snow", .ru = "Снег", .en_night = "Snow", .tw = "雪"},
};

static char* s_language_data = nullptr; // 三种语言共享一份只读 PSRAM 字符串，标签引用在切换后仍有效

static bool LangLoadData() {
    if (s_language_data) {
        return true;
    }
    auto* data = static_cast<char*>(heap_caps_malloc(kPackedLangBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    z_stream stream{};
    stream.zalloc = [](void*, unsigned count, unsigned size) -> void* {
        return heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    };
    stream.zfree = [](void*, void* address) { heap_caps_free(address); };
    stream.next_in = const_cast<uint8_t*>(kPackedLangData);
    stream.avail_in = sizeof(kPackedLangData);
    stream.next_out = reinterpret_cast<uint8_t*>(data);
    stream.avail_out = kPackedLangBytes;
    int result = data ? inflateInit(&stream) : Z_MEM_ERROR;
    if (result == Z_OK) {
        result = inflate(&stream, Z_FINISH);
        inflateEnd(&stream);
    }
    if (result != Z_STREAM_END || stream.total_out != kPackedLangBytes) {
        heap_caps_free(data);
        ESP_LOGE(TAG, "operation=load_languages result=failed zlib=%d", result);
        return false;
    }
    s_language_data = data;
    return true;
}

const char* LangCode = LANG_DEFAULT_CODE;

// 打包顺序固定为 zh-CN=0、en-US=1、zh-TW=2，须与 pack_ui_languages.py 一致。
static_assert(sizeof(kLangStarts) / sizeof(kLangStarts[0]) == 3,
              "packed languages must be zh/en/tw");
static_assert(sizeof(kLangHomeOffsets) / sizeof(kLangHomeOffsets[0]) == 3,
              "packed languages must be zh/en/tw");

static size_t LangIndex(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return 0;
    }
    if (code != nullptr &&
        (std::strcmp(code, "zh-TW") == 0 || std::strcmp(code, "zh-Hant") == 0)) {
        return 2;
    }
    return 1;  // en-US；ru-RU 未打包（GLOBAL 不启用），回退英文
}

const char* LangBookHomeLabel(const char* code) {
    if (!s_language_data) {
        return "";
    }
    // 中文书籍跟随界面繁简：zh-TW 界面显示繁體「首頁」，其余依书籍语言。
    if (code != nullptr && std::strncmp(code, "zh", 2) == 0 && LangIsTraditional()) {
        return s_language_data + kLangHomeOffsets[2];
    }
    return s_language_data + kLangHomeOffsets[LangIndex(code)];
}

#define LANG_DECL(name, zh, en, tw) const char* LangString_##name = "";
LANG_ALL_STRINGS(LANG_DECL)
#undef LANG_DECL

static const char** const kLangTargets[] = {
#define LANG_TARGET(name, zh, en, tw) &LangString_##name,
    LANG_ALL_STRINGS(LANG_TARGET)
#undef LANG_TARGET
};

static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == kPackedLangCount);

static void LangApplyLiterals(size_t language) {
    const char* text = s_language_data + kLangStarts[language];
    for (auto target : kLangTargets) {
        *target = text;
        text += std::strlen(text) + 1;
    }
}

bool LangIsChinese() {
    return LangCode != nullptr &&
           (std::strcmp(LangCode, "zh-CN") == 0 || std::strcmp(LangCode, "zh-TW") == 0);
}

bool LangIsTraditional() {
    return LangCode != nullptr && std::strcmp(LangCode, "zh-TW") == 0;
}

static void LangPersistTask(void*) {
    unsigned failures = 0;
    for (;;) {
        const char* code;
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            code = s_pending_language;
        }
        bool saved = false;
        try {
            Settings settings(kBoardUiNvsNamespace, true);
            const bool written = settings.SetString("language", code);
            saved = settings.Commit() && written;
        } catch (const std::bad_alloc&) {
            ESP_LOGE(TAG, "operation=save_language stage=allocate result=no_memory");
        }
        {
            std::lock_guard<std::mutex> lock(s_language_persist_mutex);
            if (code != s_pending_language) {
                failures = 0;
                continue;
            }
            if (saved) {
                s_pending_language = nullptr;
            }
            if (saved || ++failures >= 3) {
                s_language_writer = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(250 * failures));
    }
}

const char* LangCurrent() {
    return LangCode;
}

bool LangSetLanguage(const char* code, bool persist) {
    static constexpr const char* codes[] = {"zh-CN", "en-US", "zh-TW"};
    if (!LangLoadData()) {
        return false;
    }
    const size_t language = LangIndex(code);
    const char* normalized = codes[language];
    const bool changed = (LangCode == nullptr) || (std::strcmp(LangCode, normalized) != 0);
    LangApplyLiterals(language);
    LangCode = normalized;
    if (persist) {
        std::lock_guard<std::mutex> lock(s_language_persist_mutex);
        s_pending_language = normalized;
        if (!s_language_writer) {
            s_language_writer = true;
            if (!TaskExecutor::Schedule([] { LangPersistTask(nullptr); }, TaskDomain::Storage)) {
                s_language_writer = false;
                ESP_LOGE(TAG, "operation=save_language stage=create_task result=no_memory; RAM retained");
            }
        }
    }
    return changed;
}

void LangInitFromNvs() {
    Settings settings(kBoardUiNvsNamespace, false);
    const std::string saved = settings.GetString("language", "");
    if (saved.empty()) {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    } else {
        LangSetLanguage(saved.c_str(), false);
    }
}

struct LangStaticInit {
    LangStaticInit() {
        LangSetLanguage(LANG_DEFAULT_CODE, false);
    }
};
static LangStaticInit g_lang_static_init;


bool WeatherCodeKnown(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return false;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return true;
        }
    }
    return false;
}

const char* WeatherMapTextToCode(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(text, p.zh) == 0 || std::strcmp(text, p.tw) == 0 ||
            std::strcmp(text, p.en_day) == 0 || std::strcmp(text, p.en_night) == 0 ||
            std::strcmp(text, p.ru) == 0) {
            return p.code;
        }
    }
    return nullptr;
}

const WeatherPhenom* WeatherFindPhenom(const char* code) {
    if (code == nullptr || code[0] == '\0') {
        return nullptr;
    }
    for (const auto& p : kPhenoms) {
        if (std::strcmp(p.code, code) == 0) {
            return &p;
        }
    }
    return nullptr;
}
