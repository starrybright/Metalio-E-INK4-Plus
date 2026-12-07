#include <cstddef>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "sysmgmt/tasks/task_executor.h"
#include "assets/lang_app_store.h"
#include "assets/lang_bluetooth.h"
#include "assets/lang_charging.h"
#include "assets/lang_config.h"
#include "assets/lang_haptic.h"
#include "assets/lang_log.h"
#include "assets/lang_network.h"
#include "assets/lang_pixel.h"
#include "assets/lang_reader.h"
#include "assets/lang_screen.h"
#include "assets/lang_wallpaper.h"
#include "assets/lang_workbuddy.h"
#include "infra/storage/settings.h"
#include "business/weather/weather_cache.h"

#define TAG "Lang"

static std::mutex s_language_persist_mutex;       // 保护最新保存请求与工作任务归属
static const char* s_pending_language = nullptr;  // 仅借用规范化后的静态语言代码
static bool s_language_writer = false;            // 同时只运行一个语言保存任务

// X(name, zh, en, tw)
#define LANG_STRING_LIST(X)                                                                                                                                                                \
    X(SETTINGS_STORAGE_USB_CAMERA_RESTART, "USB摄像头占用中，请重启后再使用U盘。",                                                                                                         \
      "USB camera is in use. Restart before using USB disk.", "USB相機佔用中，請重新啟動後再使用隨身碟。")                                                                                                                              \
    X(SETTINGS_TEST_CAMERA_OK, "拍照完成", "Capture complete", "拍照完成")                                                                                                                             \
    X(SETTINGS_TEST_CAMERA_TIMEOUT, "摄像头响应超时，请重试。", "Camera timed out. Try again.", "相機反應逾時，請重試。")                                                                                            \
    X(SETTINGS_TEST_CAMERA_USB_IRQ, "USB资源不足，请重启后重试。",                                                                                                                         \
      "USB resources unavailable. Restart and try again.", "USB資源不足，請重新啟動後重試。")                                                                                                                                 \
    X(SETTINGS_TEST_CAMERA_USB_BUSY, "USB正在使用中，请关闭占用功能或重启后重试。",                                                                                                        \
      "USB is in use. Close the active function or restart and try again.", "USB正在使用中，請關閉佔用功能或重新啟動後重試。")                                                                                                                \
    X(SETTINGS_TEST_CAMERA_FAIL, "拍照失败，请检查摄像头连接。", "Capture failed. Check the camera connection.", "拍照失敗，請檢查相機連線。")                                                                           \
    X(TOUCH_MISSING_HINT, "未检测到触摸屏，请关机后检查连接。",                                                                                                                            \
      "Touchscreen not detected. Power off and check the connection.", "未偵測到觸控螢幕，請關機後檢查連線。")                                                                                                                     \
    X(STORE_PREVIOUS_PAGE, "上一页", "Previous", "上一頁")                                                                                                                                           \
    X(STORE_NEXT_PAGE, "下一页", "Next", "下一頁")                                                                                                                                                   \
    X(STORE_PAGE_RESULTS, "本页未安装应用", "Not installed on this page", "本頁未安裝應用程式")                                                                                                                  \
    X(STORE_READING_INSTALLED, "正在读取已安装应用…", "Reading installed apps…", "正在讀取已安裝應用程式…")                                                                                                           \
    X(STORE_FETCHING, "正在获取商店应用…", "Fetching store apps…", "正在取得商店應用程式…")                                                                                                                         \
    X(STORE_FETCHING_DETAIL, "正在获取应用详情…", "Fetching app details…", "正在取得應用程式詳情…")                                                                                                                 \
    X(STORE_REFRESHED, "应用列表已更新", "App list updated", "應用程式清單已更新")                                                                                                                               \
    X(STORE_OFFLINE_INSTALLED, "无法连接应用商店，已安装应用仍可使用",                                                                                                                     \
      "Cannot connect to App Store. Installed apps are still available.", "無法連線App 商店，已安裝應用程式仍可使用")                                                                                                                  \
    X(STORE_NO_INSTALLED, "暂无已安装应用", "No installed apps", "尚無已安裝應用程式")                                                                                                                           \
    X(STORE_EMPTY, "暂无可用应用", "No apps available", "尚無可用應用程式")                                                                                                                                    \
    X(STORE_QUEUED, "等待安装", "Queued", "等待安裝")                                                                                                                                                  \
    X(STORE_CANCELLING, "正在取消", "Cancelling", "正在取消")                                                                                                                                          \
    X(STORE_CANCELLED, "已取消安装", "Installation cancelled", "已取消安裝")                                                                                                                             \
    X(STORE_VERIFYING, "正在校验…", "Verifying…", "正在驗證…")                                                                                                                                          \
    X(STORE_INSTALLING, "正在安装…", "Installing…", "正在安裝…")                                                                                                                                        \
    X(STORE_REMOVING, "正在删除应用…", "Uninstalling app…", "正在刪除應用程式…")                                                                                                                                \
    X(STORE_INSTALLED_DONE, "应用已安装", "App installed", "應用程式已安裝")                                                                                                                                 \
    X(STORE_UPDATED, "应用已更新", "App updated", "應用程式已更新")                                                                                                                                          \
    X(STORE_REMOVED, "应用已删除", "App uninstalled", "應用程式已刪除")                                                                                                                                      \
    X(STORE_ALL, "全部", "All", "全部")                                                                                                                                                            \
    X(STORE_ALL_APPS, "全部应用", "All apps", "全部應用程式")                                                                                                                                              \
    X(STORE_DOWNLOADING, "下载中", "Downloading", "下載中")                                                                                                                                          \
    X(STORE_UNINSTALLED, "未安装", "Not installed", "未安裝")                                                                                                                                        \
    X(STORE_INSTALL_STATE, "安装状态", "Installation", "安裝狀態")                                                                                                                                     \
    X(STORE_DETAILS, "应用详情", "App details", "應用程式詳情")                                                                                                                                            \
    X(STORE_VERSION, "当前版本", "Version", "目前版本")                                                                                                                                                \
    X(STORE_SIZE, "应用大小", "App size", "應用程式大小")                                                                                                                                                  \
    X(STORE_CATEGORY, "类别", "Category", "類別")                                                                                                                                                  \
    X(STORE_LANGUAGE, "语言", "Languages", "語言")                                                                                                                                                 \
    X(STORE_LANGUAGE_ZH, "简体中文", "Simplified Chinese", "簡體中文")                                                                                                                                 \
    X(STORE_LANGUAGE_EN, "英语", "English", "英語")                                                                                                                                                  \
    X(STORE_LANGUAGE_ZH_TW, "繁体中文", "Traditional Chinese", "繁體中文")                                                                                                                                                \
    X(STORE_DESCRIPTION, "应用描述", "Description", "應用程式描述")                                                                                                                                        \
    X(STORE_RELEASE_NOTES, "更新说明", "Release notes", "更新說明")                                                                                                                                    \
    X(STORE_PROVIDER, "提供者", "Provider", "提供者")                                                                                                                                                \
    X(STORE_LAST_UPDATED, "最近更新", "Last updated", "最近更新")                                                                                                                                      \
    X(STORE_NOT_PROVIDED, "未提供", "Not provided", "未提供")                                                                                                                                        \
    X(STORE_LOCATION, "存储位置", "Storage", "儲存位置")                                                                                                                                               \
    X(STORE_CHECKING, "正在检查", "Checking", "正在檢查")                                                                                                                                              \
    X(STORE_CANCEL, "取消", "Cancel", "取消")                                                                                                                                                      \
    X(STORE_NO_MATCH, "暂无符合条件的应用", "No matching apps", "尚無符合條件的應用程式")                                                                                                                            \
    X(STORE_TITLE, "应用商店", "App Store", "App 商店")                                                                                                                                                \
    X(STORE_INSTALLED, "已安装", "Installed", "已安裝")                                                                                                                                              \
    X(STORE_INSTALL, "安装", "Install", "安裝")                                                                                                                                                    \
    X(STORE_CHECK_UPDATE, "检查更新", "Check for updates", "檢查更新")                                                                                                                                 \
    X(STORE_UPDATE_CONFIRM_FMT, "发现新版本 %s\n是否更新？", "New version available: %s\nUpdate this app?", "發現新版本 %s\n是否更新？")                                                                                \
    X(STORE_CONFIRM, "确认", "Confirm", "確認")                                                                                                                                                    \
    X(STORE_RUN, "打开", "Open", "開啟")                                                                                                                                                           \
    X(STORE_REMOVE, "删除应用", "Uninstall", "刪除應用程式")                                                                                                                                               \
    X(STORE_LOADING, "正在读取应用…", "Loading apps…", "正在讀取應用程式…")                                                                                                                                     \
    X(STORE_BUSY, "正在处理，请稍候…", "Working. Please wait…", "正在處理，請稍候…")                                                                                                                            \
    X(STORE_DOWNLOAD_BUSY, "正在下载中，请稍后再试", "Download in progress. Please try again later.", "正在下載中，請稍後再試")                                                                                      \
    X(STORE_CURRENT, "已是最新版本", "Already up to date", "已是最新版本")                                                                                                                                 \
    X(STORE_REMOVE_CONFIRM, "确认删除此应用？本机安装文件将被删除，可从商店重新安装。",                                                                                                    \
      "Uninstall this app? Local installation files will be deleted. You can install it again from the Store.", "確認刪除此應用程式？本機安裝檔案將被刪除，可從商店重新安裝。")                                                                            \
    X(STORE_SD_ERROR, "SD 卡不可用或写入失败，请检查 SD 卡及 USB 模式",                                                                                                                    \
      "SD card unavailable or write failed. Check the card and USB mode.", "SD 卡不可用或寫入失敗，請檢查 SD 卡及 USB 模式")                                                                                                                 \
    X(STORE_FORBIDDEN, "设备未绑定或归属异常，请检查设备绑定", "Device binding unavailable. Check device binding.", "裝置未綁定或歸屬異常，請檢查裝置綁定")                                                                        \
    X(STORE_UNAVAILABLE, "应用版本不可用，请刷新列表", "App version unavailable. Refresh the list.", "應用程式版本不可用，請重新整理清單")                                                                                       \
    X(STORE_CATALOG_EXPIRED, "应用列表已过期，请刷新", "App list expired. Refresh the list.", "應用程式清單已過期，請重新整理")                                                                                              \
    X(STORE_WITHDRAWN, "此版本已下架，请刷新列表", "This version was withdrawn. Refresh the list.", "此版本已下架，請重新整理清單")                                                                                        \
    X(STORE_PACKAGE_CHANGED, "下载信息已变化，请重新安装", "Download information changed. Install again.", "下載資訊已變化，請重新安裝")                                                                                 \
    X(STORE_RANGE_ERROR, "下载进度无效，请重新安装", "Download progress invalid. Install again.", "下載進度無效，請重新安裝")                                                                                          \
    X(STORE_UNSUPPORTED, "设备或固件不兼容，请检查固件版本", "Device or firmware incompatible. Check firmware.", "裝置或韌體不相容，請檢查韌體版本")                                                                           \
    X(STORE_SERVICE_BUSY, "服务繁忙，请稍后重试", "Service busy. Try again later.", "服務繁忙，請稍後重試")                                                                                                        \
    X(STORE_NETWORK_ERROR, "无法连接应用商店，请检查网络", "Cannot connect to App Store. Check the network.", "無法連線App 商店，請檢查網路")                                                                              \
    X(STORE_VERIFY_ERROR, "应用文件校验失败，请重新下载", "App file verification failed. Download it again.", "應用程式檔案驗證失敗，請重新下載")                                                                              \
    X(STORE_MEMORY_ERROR, "可用内存不足，请关闭其他功能后重试",                                                                                                                            \
      "Not enough memory. Close other features and try again.", "可用記憶體不足，請關閉其他功能後重試")                                                                                                                            \
    X(STORE_RUN_ERROR, "应用加载失败，请检查应用与固件的兼容性",                                                                                                                           \
      "App could not load. Check app and firmware compatibility.", "應用程式載入失敗，請檢查應用程式與韌體的相容性")                                                                                                                         \
    X(STORE_INVALID, "应用目录无效或接口版本不兼容", "Invalid app catalog or incompatible API version.", "應用程式目錄無效或介面版本不相容")                                                                                   \
    X(STORE_SERVER_ERROR, "应用商店地址无效，请检查服务配置", "Invalid store address. Check service settings.", "App 商店位址無效，請檢查服務設定")                                                                            \
    X(YUNXIN_BINDING_OPEN_AI, "请前往网易AI扫码绑定设备", "Open NetEase AI and scan the code to link your device.", "請前往網易AI掃描 QR Code 綁定裝置")                                                                        \
    X(YUNXIN_BINDING_CHECKING, "正在检查设备绑定，请稍候…", "Checking device link. Please wait...", "正在檢查裝置綁定，請稍候…")                                                                                        \
    X(YUNXIN_BINDING_SCAN, "请使用小程序扫码绑定设备\n完成绑定后即可使用此功能",                                                                                                           \
      "Scan with the mini program to link your device.\nThis feature is available once linking is complete.", "請使用小程式掃描 QR Code 綁定裝置\n完成綁定後即可使用此功能")                                                                              \
    X(YUNXIN_BINDING_RETRY, "暂时无法确认设备绑定，正在重试\n请保持网络连接",                                                                                                              \
      "Unable to confirm the device link. Retrying...\nKeep your device connected to Wi-Fi.", "暫時無法確認裝置綁定，正在重試\n請保持網路連線")                                                                                              \
    X(BOOK_FONT_DECREASE, "减小字号", "Smaller text", "減小字號")                                                                                                                                      \
    X(BOOK_FONT_INCREASE, "增加字号", "Larger text", "增加字號")                                                                                                                                       \
    X(BOOK_TURN_INTERVAL, "间隔", "Interval", "間隔")                                                                                                                                              \
    X(BOOK_DEFAULT, "默认", "Default", "預設")                                                                                                                                                     \
    X(BOOK_DECREASE, "减小", "Decrease", "減小")                                                                                                                                                   \
    X(BOOK_INCREASE, "增加", "Increase", "增加")                                                                                                                                                   \
    X(BOOK_LETTER_GAP, "字间距", "Letter spacing", "字間距")                                                                                                                                         \
    X(BOOK_INDENT, "首行缩进", "First-line indent", "首行縮排")                                                                                                                                        \
    X(BOOK_AA_STRENGTH, "强度", "Strength", "強度")                                                                                                                                                \
    X(BOOK_AA_LOW, "弱", "Low", "弱")                                                                                                                                                            \
    X(BOOK_AA_MEDIUM, "中", "Medium", "中")                                                                                                                                                      \
    X(BOOK_AA_HIGH, "强", "High", "強")                                                                                                                                                          \
    X(BOOK_FOOTER_LAYOUT, "信息布局", "Information layout", "資訊佈局")                                                                                                                                \
    X(BOOK_FOOTER_BOTTOM, "全部底部", "All at bottom", "全部底部")                                                                                                                                     \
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
    X(BOOK_UNDERLINE_POSITION, "上下位置", "Line position", "上下位置")                                                                                                                                \
    X(BOOK_INDENT_ONE, "1字", "1 char", "1字")                                                                                                                                                    \
    X(BOOK_INDENT_TWO, "2字", "2 chars", "2字")                                                                                                                                                   \
    X(BOOK_INDENT_THREE, "3字", "3 chars", "3字")                                                                                                                                                 \
    X(SETTINGS_TEST_FRONTLIGHT_START, "点击开启", "Tap to turn on", "點選開啟")                                                                                                                        \
    X(DEVICE_ACTIVATE_FIRST, "请先前往CloudZao app绑定设备", "Please link your device in the CloudZao app first", "請先前往CloudZao app綁定裝置")                                                                          \
    X(XIAOZHI_ACTIVATE_FIRST, "请先前往xiaozhi.me绑定设备", "Please link your device at xiaozhi.me first", "請先前往xiaozhi.me綁定裝置")                                                                                 \
    X(XIAOZHI_ACTIVATE_SELF_HOSTED, "请先在自建小智服务器管理页绑定设备", "Bind the device on your Xiaozhi server console first", "請先在自架小智伺服器管理頁綁定裝置")                                                                                 \
    X(STORAGE_IO_ERROR, "SD 卡读写异常，请检查后重试", "SD card read/write error. Check it and retry.", "SD 卡讀寫異常，請檢查後重試")                                                                                                                       \
    X(AUDIO_SERVICE_NOT_READY, "音频服务尚未就绪，请稍后重试", "Audio service is not ready. Try again shortly.", "音訊服務尚未就緒，請稍後重試")                                                                           \
    X(AUDIO_CALLBACK_UNAVAILABLE, "录音回调不可用，请重新进入应用", "Recording is unavailable. Reopen the app.", "錄音回呼不可用，請重新開啟應用程式")                                                                           \
    X(AUDIO_RECORDING_BUSY, "上一轮录音尚未结束，请稍后重试",                                                                                                                              \
      "The previous recording is still finishing. Try again shortly.", "上一輪錄音尚未結束，請稍後重試")                                                                                                                     \
    X(AUDIO_MIC_BUSY, "麦克风正被其他功能使用，请结束后重试",                                                                                                                              \
      "The microphone is in use. Stop the other recording and retry.", "麥克風正被其他功能使用，請結束後重試")                                                                                                                     \
    X(AUDIO_RECORDING_MEMORY, "录音内存不足，请稍后重试", "Not enough memory to record. Try again shortly.", "錄音記憶體不足，請稍後重試")                                                                               \
    X(AUDIO_PROCESSOR_FAILED, "录音处理器初始化失败，请重新进入应用",                                                                                                                      \
      "Recording initialization failed. Reopen the app.", "錄音處理器初始化失敗，請重新開啟應用程式")                                                                                                                                  \
    X(TTF_SIZE_FAILED_FMT, "无法设置字号 %d", "Cannot set font size %d", "無法設定字號 %d")                                                                                                                   \
    X(TTF_SD_IO_FAILED, "存储卡读写失败，请检查存储卡", "SD card read/write failed. Check the card.", "儲存卡讀寫失敗，請檢查儲存卡")                                                                                      \
    X(TTF_NO_GLYPHS_FMT, "字号 %d 无可用字形", "No glyphs available at size %d", "字號 %d 無可用字形")                                                                                                           \
    X(TTF_WRITE_FAILED, "字体写入失败，请检查存储卡", "Cannot write font. Check the SD card.", "字型寫入失敗，請檢查儲存卡")                                                                                             \
    X(TTF_VERIFY_FAILED, "字体校验失败，请重新转换", "Font verification failed. Convert again.", "字型驗證失敗，請重新轉換")                                                                                           \
    X(TTF_TEMPLATE_INVALID, "模板字体无效，请重新导入", "Invalid template font. Import it again.", "模板字型無效，請重新匯入")                                                                                         \
    X(TTF_ENGINE_INIT_FAILED, "字体引擎初始化失败", "Font engine initialization failed", "字型引擎初始化失敗")                                                                                                   \
    X(TTF_SOURCE_OPEN_FAILED, "无法打开源字体，请检查字体文件", "Cannot open source font. Check the file.", "無法開啟源字型，請檢查字型檔案")                                                                                \
    X(TTF_JOB_INVALID, "转换任务无效，请重新转换", "Invalid conversion job. Convert again.", "轉換任務無效，請重新轉換")                                                                                               \
    X(TTF_START_FAILED, "无法启动转换，请稍后重试", "Cannot start conversion. Try again shortly.", "無法啟動轉換，請稍後重試")                                                                                         \
    X(TTF_CANCELLED, "转换已取消", "Conversion cancelled", "轉換已取消")                                                                                                                                 \
    X(TTF_GLYPH_MEMORY, "字形缓存内存不足，请减小字号", "Not enough memory for glyphs. Reduce the font size.", "字形快取記憶體不足，請減小字號")                                                                             \
    X(TTF_CANCELLED_OR_NO_SD, "转换已取消或 SD 卡不可用", "Conversion cancelled or SD card unavailable", "轉換已取消或 SD 卡不可用")                                                                                   \
    X(ASSISTANT_PHOTO_FAILED, "无法拍照，请检查摄像头后重试", "Cannot capture. Check the camera and retry.", "無法拍照，請檢查相機後重試")                                                                               \
    X(ASSISTANT_PHOTO_BUSY, "拍照、录音或上传正在进行，请稍后重试",                                                                                                                        \
      "Capture, recording or upload in progress. Retry shortly.", "拍照、錄音或上傳正在進行，請稍後重試")                                                                                                                          \
    X(ASSISTANT_PHOTO_CLOSE, "请先关闭图片预览", "Close the image preview first.", "請先關閉圖片預覽")                                                                                                         \
    X(ASSISTANT_PHOTO_UPLOADING, "正在上传图片…", "Uploading image…", "正在上傳圖片…")                                                                                                                      \
    X(ASSISTANT_PHOTO_ANALYSIS_FAILED, "图片分析失败，照片已保留，请重试",                                                                                                                 \
      "Image analysis failed. Photo kept. Retry.", "圖片分析失敗，照片已保留，請重試")                                                                                                                                         \
    X(ASSISTANT_PHOTO_DISABLED, "识图服务未开启，照片已保留", "Image service is disabled. Photo kept.", "識圖服務未開啟，照片已保留")                                                                                    \
    X(ASSISTANT_PHOTO_SENT, "图片提问已发送", "Image question sent.", "圖片提問已傳送")                                                                                                                      \
    X(ASSISTANT_PHOTO_QUESTION_FAILED, "提问未发送，照片已保留，请重试", "Question not sent. Photo kept. Retry.", "提問未傳送，照片已保留，請重試")                                                                          \
    X(ASSISTANT_PHOTO_HISTORY_FAILED, "图片已上传，未能加入聊天记录，请重试",                                                                                                              \
      "Image uploaded but not added to chat. Retry.", "圖片已上傳，未能加入聊天紀錄，請重試")                                                                                                                                      \
    X(ASSISTANT_PHOTO_UPLOAD_FAILED, "图片上传失败，照片已保留，请重试", "Upload failed. Photo kept. Retry.", "圖片上傳失敗，照片已保留，請重試")                                                                              \
    X(ASSISTANT_RELEASE_SEND, "松开发送", "Release to send", "鬆開傳送")                                                                                                                               \
    X(ASSISTANT_SEND, "发送", "Send", "傳送")                                                                                                                                                      \
    X(ASSISTANT_USER_PREFIX, "用户：", "User: ", "使用者：")                                                                                                                                           \
    X(ASSISTANT_CONNECTING_HOLD, "正在连接语音服务，请继续按住", "Connecting to voice service. Keep holding.", "正在連線語音服務，請繼續按住")                                                                             \
    X(BOOK_IMPORT_TTF, "导入 TTF", "Import TTF", "匯入 TTF")                                                                                                                                           \
    X(BOOK_ORIENT_AUTO, "自动", "Auto", "自動")                                                                                                                                                    \
    X(BOOK_ORIENT_TITLE, "阅读方向", "Orientation", "閱讀方向")                                                                                                                                        \
    X(BOOK_WRITING_HORIZONTAL, "横排", "Horizontal", "橫排")                                                                                                                                       \
    X(BOOK_WRITING_VERTICAL, "竖排", "Vertical", "直排")                                                                                                                                           \
    X(BOOK_WRITING_TITLE, "文字排版", "Text layout", "文字排版")                                                                                                                                       \
    X(BOOK_TEXT_ALIGN, "对齐方式", "Alignment", "對齊方式") \
    X(BOOK_TEXT_ALIGN_LEFT, "左对齐", "Left", "左對齊") \
    X(BOOK_TEXT_ALIGN_JUSTIFY, "两端对齐", "Justified", "兩端對齊") \
    X(BOOK_INLINE_IMAGES, "页内插图", "Illustrations", "頁內插圖") \
    X(BOOK_ILLUSTRATION, "[插图]", "[Illustration]", "[插圖]") \
    X(BOOK_TEXT_DIRECTION, "文字方向", "Text direction", "文字方向")                                                                                                                                   \
    X(BOOK_TEXT_LEFT_TO_RIGHT, "从左往右", "Left to right", "從左往右")                                                                                                                                \
    X(BOOK_TEXT_RIGHT_TO_LEFT, "从右往左", "Right to left", "從右往左")                                                                                                                                \
    X(BOOK_TURN_SLIDE, "左右滑动", "Slide", "左右滑動")                                                                                                                                                \
    X(BOOK_TURN_PUSH, "推白翻页", "Wipe", "推白翻頁")                                                                                                                                                  \
    X(BOOK_TURN_TITLE, "翻页设置", "Page turn settings", "翻頁設定")                                                                                                                                   \
    X(BOOK_SHAKE_TURN, "晃动翻页", "Shake to turn", "晃動翻頁")                                                                                                                                        \
    X(BOOK_SHAKE_LEVEL, "灵敏度", "Sensitivity", "靈敏度")                                                                                                                                           \
    X(BOOK_AUTO_TURN, "定时翻页", "Auto turn", "定時翻頁")                                                                                                                                             \
    X(BOOK_SPACING_TITLE, "行距设置", "Line spacing", "行距設定")                                                                                                                                      \
    X(BOOK_PARA_GAP_TITLE, "段距设置", "Paragraph gap", "段距設定")                                                                                                                                    \
    X(BOOK_BACKGROUND_GRID, "方格", "Grid", "方格")                                                                                                                                                \
    X(BOOK_BACKGROUND_DOTS, "点阵", "Dots", "點陣")                                                                                                                                                \
    X(BOOK_BACKGROUND_TITLE, "阅读背景", "Background", "閱讀背景")                                                                                                                                     \
    X(BOOK_CUSTOM, "自定义", "Custom", "自訂")                                                                                                                                                     \
    X(BOOK_FONT_LOADING, "字体加载中…", "Loading fonts...", "字型載入中…")                                                                                                                                \
    X(BOOK_BOOKMARKS, "书签", "Bookmarks", "書籤")                                                                                                                                                 \
    X(BOOK_LAYOUT_WAIT, "正文正在编排，请稍后操作", "Laying out text. Try again shortly.", "正文正在編排，請稍後操作")                                                                                                 \
    X(COMMON_MEMORY_RETRY, "内存不足，请稍后操作", "Not enough memory. Try again shortly.", "記憶體不足，請稍後操作")                                                                                                \
    X(BOOK_BOOKMARKS_EMPTY, "暂无书签", "No bookmarks", "尚無書籤")                                                                                                                                    \
    X(BOOK_DURATION_HM_FMT, "%u小时%u分钟", "%uh %um", "%u小時%u分鐘")                                                                                                                                     \
    X(BOOK_READING_PROGRESS, "阅读进度", "Reading progress", "閱讀進度")                                                                                                                               \
    X(BOOK_CHAPTER_PREV, "上一章", "Prev chapter", "上一章")                                                                                                                                         \
    X(BOOK_CHAPTER_NEXT, "下一章", "Next chapter", "下一章")                                                                                                                                         \
    X(BOOK_PAGE_PREV, "上一页", "Previous page", "上一頁")                                                                                                                                           \
    X(BOOK_PAGE_NEXT, "下一页", "Next page", "下一頁")                                                                                                                                               \
    X(BOOK_PAGE_FMT, "第%d页", "Page %d", "第%d頁")                                                                                                                                                  \
    X(BOOK_COMIC_SETTING_SAVED, "设置已保存，漫画暂不支持应用此项设置",                                                                                                                    \
      "Saved. This setting does not apply to comics.", "設定已儲存，漫畫暫不支援套用此項設定")                                                                                                                                     \
    X(BOOK_FONT_SELECT, "选择字体", "Choose font", "選擇字型")                                                                                                                                         \
    X(BOOK_READING_SETTINGS, "阅读设置", "Reading settings", "閱讀設定")                                                                                                                               \
    X(BOOK_SELECTED_ITEMS_FMT, "已选 %u 项", "Selected %u", "已選 %u 項")                                                                                                                                \
    X(BOOK_TAP_MENU_REQUIRED, "至少保留一个菜单唤醒区域", "Keep at least one tap zone assigned to Menu.", "至少保留一個選單喚醒區域")                                                                                  \
    X(TTF_SOURCE, "源字体", "Source font", "源字型")                                                                                                                                                 \
    X(TTF_OUTPUT, "输出", "Output", "輸出")                                                                                                                                                        \
    X(TTF_SUCCESS, "字体转换成功，已加入字体列表", "Font converted and added to the font list.", "字型轉換成功，已加入字型清單")                                                                                           \
    X(TTF_CONVERTING, "转换中", "Converting", "轉換中")                                                                                                                                              \
    X(TTF_FAILED, "转换失败", "Conversion failed", "轉換失敗")                                                                                                                                         \
    X(TTF_EMPTY, "未找到 TTF/OTF 字体\n请放入 SD 卡 metalio/e-ink/fonts_ttf 目录",                                                                                                         \
      "No TTF/OTF fonts found\nPlace fonts in metalio/e-ink/fonts_ttf on the SD card", "未找到 TTF/OTF 字型\n請放入 SD 卡 metalio/e-ink/fonts_ttf 目錄")                                                                                                     \
    X(TTF_SIZE_RANGE, "字号（20–80px）", "Font size (20–80px)", "字號（20–80px）")                                                                                                                            \
    X(TTF_OVERWRITE_HINT, "同名 .ef 文件将被覆盖。离开页面或待机将取消转换，请勿拔卡。\n直接应用会降低翻页速度。",                                                                         \
      "Existing .ef files with the same name will be replaced. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.\nApplying directly slows page turns.", "同名 .ef 檔案將被覆蓋。離開頁面或待機將取消轉換，請勿拔除 SD 卡。\n直接套用會降低翻頁速度。") \
    X(TTF_START, "开始转换", "Convert", "開始轉換")                                                                                                                                                    \
    X(TTF_APPLY, "直接应用", "Apply directly", "直接套用")                                                                                                                                             \
    X(TTF_APPLY_FAILED, "字体加载失败，请检查字体文件或减小字号",                                                                                                                          \
      "Cannot load font. Check the file or reduce the size.", "字型載入失敗，請檢查字型檔案或減小字號")                                                                                                                              \
    X(TTF_OUTPUT_NAME_TOO_LONG, "输出名称过长或无效，请缩短源字体文件名后重试",                                                                                                            \
      "Output name too long or invalid. Shorten the source filename and retry.", "輸出名稱過長或無效，請縮短源字型檔名後重試")                                                                                                           \
    X(TTF_GENERATING, "正在生成字库", "Generating font", "正在生成字型檔")                                                                                                                                   \
    X(TTF_PROGRESS_HINT, "转换完成后，字库将加入字体列表。离开页面或待机将取消转换，请勿拔卡。",                                                                                           \
      "The converted font will appear in the font list. Leaving this page or entering standby cancels conversion. Keep the SD card inserted.", "轉換完成後，字型檔將加入字型清單。離開頁面或待機將取消轉換，請勿拔卡。")                                             \
    X(TTF_FAILED_FMT, "转换失败：%.60s", "Conversion failed: %.60s", "轉換失敗：%.60s")                                                                                                                       \
    X(TTF_BACK_TO_LIST, "返回导入列表", "Back to imports", "返回匯入清單")                                                                                                                                 \
    X(BOOK_VIEW_COVER, "封面", "Covers", "封面")                                                                                                                                                   \
    X(BOOK_VIEW_LIST, "列表", "List", "清單")                                                                                                                                                      \
    X(BOOK_WEEK_READING, "本周阅读", "This week", "本週閱讀")                                                                                                                                          \
    X(BOOK_MINUTES_FMT, "%.1f 分钟", "%.1f min", "%.1f 分鐘")                                                                                                                                           \
    X(BOOK_WEEK_MON, "一", "M", "一")                                                                                                                                                            \
    X(BOOK_WEEK_TUE, "二", "T", "二")                                                                                                                                                            \
    X(BOOK_WEEK_WED, "三", "W", "三")                                                                                                                                                            \
    X(BOOK_WEEK_THU, "四", "T", "四")                                                                                                                                                            \
    X(BOOK_WEEK_FRI, "五", "F", "五")                                                                                                                                                            \
    X(BOOK_WEEK_SAT, "六", "S", "六")                                                                                                                                                            \
    X(BOOK_WEEK_SUN, "日", "S", "日")                                                                                                                                                            \
    X(BOOK_WEEK_DURATION, "本周阅读时长", "This week", "本週閱讀時長")                                                                                                                                     \
    X(BOOK_TOTAL_DURATION, "总阅读时长", "Total reading time", "總閱讀時長")                                                                                                                             \
    X(TRANSFER_SD_CAPACITY_FAILED, "SD 卡容量读取失败", "Cannot read SD card capacity", "SD 卡容量讀取失敗")                                                                                                    \
    X(TRANSFER_RECOVERY_FAILED, "目录读取或上传恢复失败", "Cannot read directory or recover uploads", "目錄讀取或上傳復原失敗")                                                                                      \
    X(TRANSFER_DIRECTORY_MISSING, "目录不存在", "Directory not found", "目錄不存在")                                                                                                                     \
    X(TRANSFER_DIRECTORY_FAILED, "目录读取失败，请检查 SD 卡后刷新",                                                                                                                       \
      "Cannot read directory. Check the SD card and refresh.", "目錄讀取失敗，請檢查 SD 卡後重新整理")                                                                                                                             \
    X(TRANSFER_DOWNLOAD_BUSY, "上传期间暂不支持下载，请完成后重试",                                                                                                                        \
      "Wait for the upload to finish before downloading.", "上傳期間暫不支援下載，請完成後重試")                                                                                                                                 \
    X(TRANSFER_READ_FAILED, "无法读取", "Cannot read file", "無法讀取")                                                                                                                                \
    X(TRANSFER_SD_FULL, "SD 卡空间不足，原文件保留", "SD card is full. The original file is preserved.", "SD 卡空間不足，原檔案保留")                                                                                   \
    X(TRANSFER_MEMORY, "设备内存不足，上传已停止，原文件保留；请稍后重试",                                                                                                                 \
      "Not enough memory. Upload stopped; the original file is preserved. Try again shortly.", "裝置記憶體不足，上傳已停止，原檔案保留；請稍後重試")                                                                                             \
    X(STORAGE_RESTART_REQUIRED, "内存卡状态异常，请重启设备后再试",                                                                                                                        \
      "SD card error. Restart the device and try again.", "記憶體卡狀態異常，請重新啟動裝置後再試")                                                                                                                                  \
    X(TRANSFER_WRITE_FAILED, "SD 卡写入失败，原文件保留；请检查内存卡后重试",                                                                                                              \
      "SD card write failed. The original file is preserved. Check the card and retry.", "SD 卡寫入失敗，原檔案保留；請檢查記憶體卡後重試")                                                                                                   \
    X(TRANSFER_DISCONNECTED, "连接中断，未提交的文件已清理，原文件保留",                                                                                                                   \
      "Disconnected. Uncommitted files were removed; the original file is preserved.", "連線中斷，未提交的檔案已清理，原檔案保留")                                                                                                     \
    X(TRANSFER_UPLOAD_BUSY, "已有上传在进行，请稍后重试", "An upload is in progress. Try again shortly.", "已有上傳在進行，請稍後重試")                                                                                  \
    X(TRANSFER_INVALID_ID, "上传任务标识无效", "Invalid upload ID", "上傳任務識別碼無效")                                                                                                                        \
    X(TRANSFER_ALREADY_HANDLED, "此上传任务已处理，请刷新目录确认结果",                                                                                                                    \
      "Upload already processed. Refresh the directory to check the result.", "此上傳任務已處理，請重新整理目錄確認結果")                                                                                                              \
    X(TRANSFER_ENCODING_UNSUPPORTED, "不支持此上传编码，请刷新页面重试",                                                                                                                   \
      "Unsupported upload encoding. Refresh the page and retry.", "不支援此上傳編碼，請重新整理頁面重試")                                                                                                                          \
    X(TRANSFER_INVALID_FILE, "文件名、路径或文件大小无效", "Invalid file name, path or size", "檔名、路徑或檔案大小無效")                                                                                              \
    X(TRANSFER_INVALID_SIZE, "文件大小无效", "Invalid file size", "檔案大小無效")                                                                                                                          \
    X(TRANSFER_SD_CAPACITY_UNAVAILABLE, "无法读取 SD 卡容量", "Cannot read SD card capacity", "無法讀取 SD 卡容量")                                                                                              \
    X(TRANSFER_EXISTS_CHOOSE, "已存在同名项目，请重新选择处理方式",                                                                                                                        \
      "An item with this name already exists. Choose how to proceed.", "已存在同名項目，請重新選擇處理方式")                                                                                                                     \
    X(TRANSFER_TARGET_CHECK_FAILED, "无法检查目标文件", "Cannot check the destination file", "無法檢查目標檔案")                                                                                               \
    X(TRANSFER_TEMP_FAILED, "无法创建临时文件，原文件保留",                                                                                                                                \
      "Cannot create temporary file. The original file is preserved.", "無法建立臨時檔案，原檔案保留")                                                                                                                     \
    X(TRANSFER_INCOMPLETE, "上传不完整，原文件保留", "Incomplete upload. The original file is preserved.", "上傳不完整，原檔案保留")                                                                                 \
    X(TRANSFER_CANCELLED, "上传已取消，原文件保留", "Upload cancelled. The original file is preserved.", "上傳已取消，原檔案保留")                                                                                   \
    X(TRANSFER_TARGET_CHANGED, "同名项目已变化，请重新上传", "The destination item has changed. Upload again.", "同名項目已變化，請重新上傳")                                                                            \
    X(TRANSFER_TARGET_CHECK_PRESERVED, "无法检查目标文件，原文件保留",                                                                                                                     \
      "Cannot check the destination file. The original file is preserved.", "無法檢查目標檔案，原檔案保留")                                                                                                                \
    X(TRANSFER_BACKUP_FAILED, "无法保护原文件，已取消覆盖",                                                                                                                                \
      "Cannot back up the original file. Replacement cancelled.", "無法保護原檔案，已取消覆蓋")                                                                                                                          \
    X(TRANSFER_COMMIT_FAILED, "提交失败，原文件保留", "Save failed. The original file is preserved.", "提交失敗，原檔案保留")                                                                                      \
    X(TRANSFER_RESTORE_FAILED, "提交失败，原文件备份已保留，恢复 SD 卡后刷新目录重试",                                                                                                     \
      "Save failed. The original backup is preserved. Restore the SD card, refresh and retry.", "提交失敗，原檔案備份已保留，復原 SD 卡後重新整理目錄重試")                                                                                            \
    X(TRANSFER_INVALID_STREAM, "压缩流或数据长度错误，原文件保留",                                                                                                                         \
      "Invalid compressed data or length. The original file is preserved.", "壓縮流或資料長度錯誤，原檔案保留")                                                                                                                \
    X(TRANSFER_UPLOAD_MISSING, "未找到此连接的上传任务", "No upload found for this connection", "未找到此連線的上傳任務")                                                                                            \
    X(TRANSFER_INVALID_COMMAND, "上传命令无效", "Invalid upload command", "上傳指令無效")                                                                                                                  \
    X(TRANSFER_PATH_BUSY, "此路径正在上传，请完成后重试", "An upload is using this path. Wait for it to finish.", "此路徑正在上傳，請完成後重試")                                                                          \
    X(TRANSFER_CREATE_FAILED, "创建失败", "Creation failed", "建立失敗")                                                                                                                               \
    X(TRANSFER_DELETE_ROOT_INVALID, "路径无效或不允许删除根目录",                                                                                                                          \
      "Invalid path or root directory deletion is not allowed", "路徑無效或不允許刪除根目錄")                                                                                                                            \
    X(TRANSFER_DIRECTORY_BUSY, "此路径包含正在上传的文件，请完成后重试",                                                                                                                   \
      "This directory contains an active upload. Wait for it to finish.", "此路徑包含正在上傳的檔案，請完成後重試")                                                                                                                  \
    X(TRANSFER_DELETE_PARTIAL,                                                                                                                                                             \
      "部分项目未删除，可能是文件使用中、路径过长或 SD 卡异常；已删除内容无法恢复，请刷新确认",                                                                                            \
      "Some items could not be deleted. Files may be in use, paths too long, or the SD card faulty. Deleted items cannot be restored. Refresh to check.", "部分項目未刪除，可能是檔案使用中、路徑過長或 SD 卡異常；已刪除內容無法復原，請重新整理確認")                                  \
    X(TRANSFER_PATH_UNAVAILABLE, "路径过长或目录暂不可用", "Path is too long or directory is unavailable", "路徑過長或目錄暫不可用")                                                                                 \
    X(TRANSFER_EXISTS, "已存在同名项目", "An item with this name already exists", "已存在同名項目")                                                                                                          \
    X(TRANSFER_ITEM_CHECK_FAILED, "无法检查目标项目", "Cannot check the destination item", "無法檢查目標項目")                                                                                                 \
    X(TRANSFER_RENAME_FAILED, "改名失败", "Rename failed", "改名失敗")                                                                                                                                 \
    X(TRANSFER_MOVE_SELF, "不能移动到自身或子目录", "Cannot move into itself or a subdirectory", "不能移動到自身或子目錄")                                                                                           \
    X(TRANSFER_DEST_UNAVAILABLE, "路径过长或目标目录暂不可用", "Path is too long or destination is unavailable", "路徑過長或目標目錄暫不可用")                                                                           \
    X(TRANSFER_DEST_EXISTS, "目标已存在同名项目", "An item with this name already exists at the destination", "目標已存在同名項目")                                                                              \
    X(TRANSFER_MOVE_FAILED, "移动失败", "Move failed", "移動失敗")                                                                                                                                     \
    X(TRANSFER_HOTSPOT_STOPPING, "热点正在关闭", "Hotspot is shutting down", "熱點正在關閉")                                                                                                               \
    X(TRANSFER_REQUEST_BUSY, "文件请求繁忙，请稍后重试", "File service is busy. Try again shortly.", "檔案請求繁忙，請稍後重試")                                                                                       \
    X(CLOUD_WIFI_PREPARING, "正在准备WIFI传输…", "Preparing Wi-Fi transfer...", "正在準備WIFI傳輸…")                                                                                                            \
    X(CLOUD_TAB_WIFI, "WIFI传输", "Wi-Fi", "WIFI傳輸")                                                                                                                                                 \
    X(COMMON_RESTART, "重启", "Restart", "重新啟動")                                                                                                                                                   \
    X(NETWORK_SCANNING_SHORT, "正在扫描", "Scanning", "正在掃描")                                                                                                                                      \
    X(NETWORK_SAVED_COUNT_FMT, "已保存（%d）", "Saved (%d)", "已儲存（%d）")                                                                                                                               \
    X(NETWORK_UNSAVED_COUNT_FMT, "未保存（%d）", "Unsaved (%d)", "未儲存（%d）")                                                                                                                           \
    X(NETWORK_NO_SAVED_NEARBY, "附近暂无已保存网络", "No saved networks nearby", "附近尚無已儲存網路")                                                                                                           \
    X(NETWORK_NO_UNSAVED_NEARBY, "附近暂无未保存网络", "No unsaved networks nearby", "附近尚無未儲存網路")                                                                                                       \
    X(NETWORK_TRANSFER_READY, "WIFI传输已就绪", "Wi-Fi transfer is ready", "WIFI傳輸已就緒")                                                                                                                 \
    X(NETWORK_TRANSFER_OPEN_HINT, "手机或电脑连接同一WIFI\n扫码或用浏览器打开下方网址",                                                                                                    \
      "Connect your phone or computer to the same Wi-Fi network.\nScan the code or open the address below in a browser.", "手機或電腦連線同一WIFI\n掃描 QR Code 或用瀏覽器開啟下方網址")                                                                  \
    X(NETWORK_TRANSFER_STOP_HINT, "切换传输方式或退出传输页将停止传输",                                                                                                                    \
      "Switching transfer mode or leaving this page stops the transfer.", "切換傳輸方式或退出傳輸頁將停止傳輸")                                                                                                                  \
    X(NETWORK_BACK_TO_LIST, "返回列表", "Back to list", "返回清單")                                                                                                                                    \
    X(NETWORK_CURRENT_SSID_FMT, "当前网络：%s", "Network: %s", "目前網路：%s")                                                                                                                             \
    X(QUICK_ENABLED, "已开启", "On", "已開啟")                                                                                                                                                       \
    X(QUICK_DISABLED, "已关闭", "Off", "已關閉")                                                                                                                                                     \
    X(QUICK_SWITCHING, "切换中", "Switching", "切換中")                                                                                                                                              \
    X(QUICK_FAILED, "请重试", "Retry", "請重試")                                                                                                                                                     \
    X(QUICK_CONNECTED, "已连接", "Connected", "已連線")                                                                                                                                              \
    X(QUICK_CONNECTING, "连接中", "Connecting", "連線中")                                                                                                                                            \
    X(QUICK_DISCONNECTED, "未连接", "Offline", "未連線")                                                                                                                                             \
    X(SETTINGS_DISPLAY_GRAY_HINT, "清屏后显示 16 阶原生灰度；00 为黑，15 为白。",                                                                                                          \
      "After clearing, 16 native gray levels are displayed: 00 is black; 15 is white.", "清除畫面後顯示 16 階原生灰階；00 為黑，15 為白。")                                                                                                    \
    X(SETTINGS_DISPLAY_BUSY, "屏幕忙，请稍后重试。", "Display is busy. Try again shortly.", "螢幕忙，請稍後重試。")                                                                                                \
    X(SETTINGS_TEST_DISPLAY, "显示测试", "Display test", "顯示測試")                                                                                                                                   \
    X(SETTINGS_DISPLAY_START_HINT, "点击“16 阶灰阶”开始测试。\n下方应显示从黑到白的 16 条灰阶，编号 00–15。",                                                                              \
      "Tap 16 gray levels to start.\n16 bars from black to white should appear below, numbered 00–15.", "點選「16 階灰階」開始測試。\n下方應顯示從黑到白的 16 條灰階，編號 00–15。")                                                                                    \
    X(SETTINGS_DISPLAY_GRAY, "16 阶灰阶", "16 gray levels", "16 階灰階")                                                                                                                                \
    X(SETTINGS_DISPLAY_DITHER, "点阵灰阶对照", "Dither comparison", "點陣灰階對照")                                                                                                                        \
    X(SETTINGS_DISPLAY_DITHER_HINT, "黑白点阵对照：用黑白像素模拟灰度。",                                                                                                                  \
      "Dither comparison: black and white pixels simulate gray levels.", "黑白點陣對照：用黑白畫素模擬灰階。")                                                                                                                   \
    X(SETTINGS_DISPLAY_RETEST_HINT, "可重复点击测试；NEXT 重测，PREV 返回。",                                                                                                              \
      "Tap to repeat. NEXT retests; PREV goes back.", "可重複點選測試；NEXT 重測，PREV 返回。")                                                                                                                                      \
    X(WB_STATUS_QUERYING, "（状态查询中）", "(Checking)", "（狀態查詢中）")                                                                                                                                  \
    X(WB_STATUS_FAILED, "（查询失败）", "(Check failed)", "（查詢失敗）")                                                                                                                                  \
    X(WB_STATUS_ONLINE, "（在线）", "(Online)", "（線上）")                                                                                                                                            \
    X(WB_STATUS_OFFLINE, "（离线）", "(Offline)", "（離線）")                                                                                                                                          \
    X(WB_STATUS_UNKNOWN, "（未知）", "(Unknown)", "（未知）")                                                                                                                                          \
    X(WB_AUTH_CHECKING, "正在检查 WorkBuddy 授权…", "Checking WorkBuddy authorization...", "正在檢查 WorkBuddy 授權…")                                                                                                 \
    X(WB_SYNC_MESSAGES, "同步消息", "Sync messages", "同步訊息")                                                                                                                                       \
    X(WB_REFRESHING, "刷新中", "Refreshing", "重新整理中")                                                                                                                                               \
    X(WB_AUTH_SAVED_CHECKING, "设备授权已保存，正在确认电脑连接…",                                                                                                                         \
      "Authorization saved. Checking the computer connection...", "裝置授權已儲存，正在確認電腦連線…")                                                                                                                          \
    X(WB_CONNECTED, "电脑已连接，可以开始使用。", "Computer connected. Ready to use.", "電腦已連線，可以開始使用。")                                                                                                     \
    X(WB_BOUND_OFFLINE, "设备已绑定，电脑暂未连接。\n请在电脑打开对应账号的 WorkBuddy，连接后从菜单“同步消息”重试。",                                                                      \
      "Device linked; computer is offline.\nOpen WorkBuddy on your computer with the linked account, then choose Sync messages from the menu.", "裝置已綁定，電腦暫未連線。\n請在電腦開啟對應帳號的 WorkBuddy，連線後從選單「同步訊息」重試。")                                            \
    X(WB_BOUND_CONNECT_FAILED, "设备已绑定，暂时无法连接电脑：\n", "Device linked. Cannot connect to the computer:\n", "裝置已綁定，暫時無法連線電腦：\n")                                                                     \
    X(WB_RELINK_HINT, "\n\n处理提示中的问题后，再点击右上角菜单“重新绑定”。",                                                                                                              \
      "\n\nResolve the issue, then choose Relink from the top-right menu.", "\n\n處理提示中的問題後，再點選右上角選單「重新綁定」。")                                                                                                                \
    X(WB_SYNC_RETRY_HINT, "\n\n无需重复扫码，可从菜单“同步消息”重试。",                                                                                                                    \
      "\n\nChoose Sync messages from the menu to retry. No need to scan again.", "\n\n無需重複掃描 QR Code，可從選單「同步訊息」重試。")                                                                                                           \
    X(WB_QR_GENERATING, "正在生成新的授权二维码…", "Generating a new authorization code...", "正在生成新的授權 QR Code…")                                                                                               \
    X(WB_SCAN_FRIEND, "请朋友扫码，用自己的账号完成授权",                                                                                                                                  \
      "Ask your friend to scan and authorize with their own account.", "請朋友掃描 QR Code，用自己的帳號完成授權")                                                                                                                     \
    X(WB_SCAN_AUTHORIZE, "请用手机扫码登录并授权", "Scan with your phone to sign in and authorize.", "請用手機掃描 QR Code 登入並授權")                                                                                       \
    X(WB_AUTH_INCOMPLETE, "授权未完成，请刷新二维码重试", "Authorization incomplete. Refresh the code and retry.", "授權未完成，請重新整理 QR Code 重試")                                                                         \
    X(WB_QR_EXPIRED, "二维码已过期，请点击刷新", "Code expired. Tap Refresh.", "QR Code 已過期，請點選重新整理")                                                                                                             \
    X(WB_AUTH_RECONNECTING, "网络暂时中断，正在重新查询授权…",                                                                                                                             \
      "Connection interrupted. Checking authorization again...", "網路暫時中斷，正在重新查詢授權…")                                                                                                                           \
    X(WB_AUTHORIZE_PHONE, "请在手机上完成腾讯 WorkBuddy 授权",                                                                                                                             \
      "Complete Tencent WorkBuddy authorization on your phone.", "請在手機上完成騰訊 WorkBuddy 授權")                                                                                                                           \
    X(WB_WAIT_CLOSE, "正在等待上一次连接关闭…", "Waiting for the previous connection to close...", "正在等待上一次連線關閉…")                                                                                         \
    X(WB_WAIT_MEMORY, "内存不足，正在等待资源释放…", "Not enough memory. Waiting for resources...", "記憶體不足，正在等待資源釋放…")                                                                                        \
    X(WB_RELINK_PREPARING, "正在准备重新绑定…", "Preparing to relink...", "正在準備重新綁定…")                                                                                                                  \
    X(WB_LINK_CHECKING, "正在检查绑定，请稍候…", "Checking device link. Please wait...", "正在檢查綁定，請稍候…")                                                                                                   \
    X(WB_REPLY_INTERRUPTED, "助理指令已受理，但自动读取中断：\n",                                                                                                                          \
      "Request accepted, but reply retrieval was interrupted:\n", "助理指令已受理，但自動讀取中斷：\n")                                                                                                                          \
    X(WB_TASK_CONTINUES_HINT, "\n\n助理任务可能继续执行。可从菜单“同步消息”查看，请勿重复发送同一指令。",                                                                                  \
      "\n\nThe task may still be running. Choose Sync messages to check. Avoid sending the same request again.", "\n\n助理任務可能繼續執行。可從選單「同步訊息」檢視，請勿重複傳送同一指令。")                                                                           \
    X(WB_REPLY_TIMEOUT,                                                                                                                                                                    \
      "助理指令已受理，三分钟内暂未读到回复。助理任务仍可能继续执行，稍后可从菜单“同步消息”查看，请勿重复发送同一指令。",                                                                  \
      "Request accepted, but no reply received within three minutes. The task may still be running. Choose Sync messages later to check. Avoid sending the same request again.", "助理指令已受理，三分鐘內暫未讀到回覆。助理任務仍可能繼續執行，稍後可從選單「同步訊息」檢視，請勿重複傳送同一指令。")           \
    X(WB_RECORDING_CANCELLED, "录音已取消", "Recording cancelled", "錄音已取消")                                                                                                                         \
    X(AUDIO_MODULE_INIT_FAILED, "音频模块初始化失败，请检查模块连接后重启设备",                                                                                                            \
      "Audio module initialization failed. Check the connection and restart the device.", "音訊模組初始化失敗，請檢查模組連線後重新啟動裝置")                                                                                                  \
    X(AUDIO_MODULE_NOT_READY, "音频模块尚未就绪，请稍后重试", "Audio module is not ready. Try again shortly.", "音訊模組尚未就緒，請稍後重試")                                                                             \
    X(WB_RECORDING_TASK_BUSY, "录音任务暂忙，请稍后重试", "Recording is busy. Try again shortly.", "錄音任務暫忙，請稍後重試")                                                                                         \
    X(WB_SEND_UNCONFIRMED_HINT, "\n\n发送结果尚未确认，请先查看助理消息，避免重复发送同一指令。",                                                                                          \
      "\n\nDelivery is unconfirmed. Check assistant messages before sending the request again.", "\n\n傳送結果尚未確認，請先檢視助理訊息，避免重複傳送同一指令。")                                                                                           \
    X(WB_RECOGNITION_INCOMPLETE_HINT, "\n\n本次识别未完成，指令未发送到电脑。",                                                                                                            \
      "\n\nRecognition did not finish. The request was not sent to the computer.", "\n\n本次識別未完成，指令未傳送到電腦。")                                                                                                         \
    X(WB_PREVIOUS_CLOSING, "上一轮连接正在关闭，请稍后再试", "The previous connection is closing. Try again shortly.", "上一輪連線正在關閉，請稍後再試")                                                                     \
    X(WB_CONTEXT_MEMORY, "请求上下文内存不足，请稍后再试", "Not enough memory for the request. Try again shortly.", "請求上下文記憶體不足，請稍後再試")                                                                        \
    X(WB_TASK_MEMORY, "语音或消息任务内存不足，请稍后再试",                                                                                                                                \
      "Not enough memory for voice or messages. Try again shortly.", "語音或訊息任務記憶體不足，請稍後再試")                                                                                                                       \
    X(WB_HOLD_TO_SPEAK_HINT, "请持续按住，看到倾听波形后再说话（至少半秒）",                                                                                                               \
      "Keep holding. Speak after the listening waveform appears (at least half a second).", "請持續按住，看到傾聽波形後再說話（至少半秒）")                                                                                                \
    X(WB_RECORDING_FINISH_BUSY, "录音收尾任务暂忙，请稍后重试", "Recording is finishing. Try again shortly.", "錄音收尾任務暫忙，請稍後重試")                                                                              \
    X(WB_MINUTE_SUFFIX, " 分钟", " min", " 分鐘")                                                                                                                                                   \
    X(WB_SECOND_SUFFIX, " 秒", " sec", " 秒")                                                                                                                                                     \
    X(WB_CONFIRM_PHONE, "请在手机上确认绑定", "Confirm the device link on your phone.", "請在手機上確認綁定")                                                                                                    \
    X(WB_QR_VALIDITY_PREFIX, "手机扫码绑定助理\n二维码有效期 ",                                                                                                                            \
      "Scan with your phone to link the assistant\nCode valid for ", "手機掃描 QR Code 綁定助理\nQR Code 有效期 ")                                                                                                                       \
    X(WB_QR_FAILED, "二维码生成失败，请点击刷新重试。", "Cannot generate code. Tap Refresh to retry.", "QR Code 生成失敗，請點選重新整理重試。")                                                                                     \
    X(WB_QR_DISPLAY_FAILED, "二维码暂时无法显示", "Cannot display the code", "QR Code 暫時無法顯示")                                                                                                               \
    X(WB_RELINK_WAIT, "正在准备重新绑定，请稍候…", "Preparing to relink. Please wait...", "正在準備重新綁定，請稍候…")                                                                                                  \
    X(WB_RECOGNIZING, "正在识别…", "Recognizing...", "正在識別…")                                                                                                                                       \
    X(WB_SYNCING, "正在同步消息…", "Syncing messages...", "正在同步訊息…")                                                                                                                                  \
    X(WB_SENDING, "正在发送…", "Sending...", "正在傳送…")                                                                                                                                               \
    X(WB_PROCESSING, "助理正在处理…", "Assistant is working...", "助理正在處理…")                                                                                                                           \
    X(WB_NO_MESSAGES, "暂无可同步的文本消息", "No text messages to sync", "尚無可同步的文字訊息")                                                                                                                  \
    X(WB_SYNCED, "消息已同步", "Messages synced", "訊息已同步")                                                                                                                                          \
    X(WB_LAYOUT_FAILED, "消息排版失败，请稍后重试", "Cannot lay out messages. Try again shortly.", "訊息排版失敗，請稍後重試")                                                                                         \
    X(WB_RELINK, "重新绑定", "Relink", "重新綁定")                                                                                                                                                     \
    X(WB_RELINK_TITLE, "重新绑定助理账号？", "Relink the assistant account?", "重新綁定助理帳號？")                                                                                                              \
    X(WB_RELINK_WARNING, "新账号授权成功前，保留原绑定。已提交的任务可能继续执行。",                                                                                                       \
      "The current link is kept until the new account is authorized. Submitted tasks may continue running.", "新帳號授權成功前，保留原綁定。已提交的任務可能繼續執行。")                                                                               \
    X(WB_RELINK_CANCEL, "暂不更换", "Keep current", "暫不更換")                                                                                                                                        \
    X(WB_RELINK_CONTINUE, "继续绑定", "Continue", "繼續綁定")                                                                                                                                          \
    X(WB_SCAN_LINK, "请使用手机扫码绑定", "Scan with your phone to link the device.", "請使用手機掃描 QR Code 綁定")                                                                                                      \
    X(WB_STOPPED_HINT, "本次录音或等待已停止。已提交的任务可能继续执行，可同步消息查看。",                                                                                                 \
      "Recording or waiting stopped. Submitted tasks may continue running. Sync messages to check.", "本次錄音或等待已停止。已提交的任務可能繼續執行，可同步訊息檢視。")                                                                                       \
    X(WB_STOPPED, "已停止录音或等待，可继续对话", "Recording or waiting stopped. You can continue chatting.", "已停止錄音或等待，可繼續對話")                                                                              \
    X(WB_WELCOME_READY, "已经准备好了，随时可以开始对话。", "Ready whenever you are. Start a conversation.", "已經準備好了，隨時可以開始對話。")                                                                               \
    X(WB_WELCOME_TASK, "今天想处理些什么？我来帮你一起完成。", "What would you like to work on today?", "今天想處理些什麼？我來幫你一起完成。")                                                                                    \
    X(WB_WELCOME_IDEAS, "有什么想法或安排，都可以说给我听。", "Tell me about your ideas or plans.", "有什麼想法或安排，都可以說給我聽。")                                                                                        \
    X(WB_HISTORY_MEMORY, "历史内存不足，请稍后重试", "Not enough memory for chat history. Try again shortly.", "歷史記憶體不足，請稍後重試")                                                                             \
    X(WB_ME_PREFIX, "我：", "Me: ", "我：")                                                                                                                                                        \
    X(WB_ASSISTANT_PREFIX, "助理：", "Assistant: ", "助理：")                                                                                                                                        \
    X(AUDIO_SERVICE_START_FAILED, "音频服务启动失败，请稍后重试", "Audio service failed to start. Try again shortly.", "音訊服務啟動失敗，請稍後重試")                                                                     \
    X(WB_STORAGE_TASK_BUSY, "设备存储任务暂忙，请稍后重试", "Device storage task is busy. Try again shortly.", "裝置儲存任務暫忙，請稍後重試")                                                                             \
    X(WB_STORAGE_BUSY, "设备存储暂忙，请稍后重试", "Device storage is busy. Try again shortly.", "裝置儲存暫忙，請稍後重試")                                                                                           \
    X(WB_ENDPOINT_MISSING, "尚未配置 WorkBuddy 服务地址", "WorkBuddy service address is not configured.", "尚未設定 WorkBuddy 服務位址")                                                                                  \
    X(WB_NETWORK_SETTINGS_HINT, "网络未连接，请先在设置中连接网络", "No network. Connect in Settings first.", "網路未連線，請先在設定中連線網路")                                                                              \
    X(WB_CONNECTION_CREATE_FAILED, "无法创建网络连接，请稍后再试",                                                                                                                         \
      "Cannot create a network connection. Try again shortly.", "無法建立網路連線，請稍後再試")                                                                                                                            \
    X(WB_SERVICE_TIMEOUT, "服务连接失败或请求超时，请稍后重试",                                                                                                                            \
      "Service connection failed or request timed out. Try again shortly.", "服務連線失敗或請求逾時，請稍後重試")                                                                                                                \
    X(WB_RESPONSE_TIMEOUT, "等待服务响应超时，请稍后重试", "Service response timed out. Try again shortly.", "等待服務回應逾時，請稍後重試")                                                                               \
    X(WB_RESPONSE_READ_FAILED, "服务响应读取失败，请稍后重试", "Cannot read service response. Try again shortly.", "服務回應讀取失敗，請稍後重試")                                                                         \
    X(WB_RESPONSE_TOO_LONG, "服务响应过长，请稍后重试", "Service response is too long. Try again shortly.", "服務回應過長，請稍後重試")                                                                                \
    X(WB_HTTP_ERROR_PREFIX, "服务暂时不可用（HTTP ", "Service unavailable (HTTP ", "服務暫時不可用（HTTP ")                                                                                                         \
    X(WB_RESPONSE_INVALID, "服务返回异常，请稍后重试", "Invalid service response. Try again shortly.", "服務返回異常，請稍後重試")                                                                                     \
    X(WB_NO_REPLY, "服务没有返回回复，请稍后重试", "No reply from the service. Try again shortly.", "服務沒有返回回覆，請稍後重試")                                                                                        \
    X(WB_VOICE_ENDPOINT_MISSING, "尚未配置实时语音服务地址", "Live voice service address is not configured.", "尚未設定即時語音服務位址")                                                                              \
    X(WB_TOKEN_MISSING_SCAN, "设备授权凭证缺失，请重新扫码授权",                                                                                                                           \
      "Authorization credentials are missing. Scan again to authorize.", "裝置授權憑證缺失，請重新掃描 QR Code 授權")                                                                                                                   \
    X(WB_VOICE_ENDPOINT_INVALID, "实时语音服务地址格式无效", "Invalid live voice service address", "即時語音服務位址格式無效")                                                                                         \
    X(WB_RECORDING_BUFFER_MEMORY, "录音缓存内存不足，请稍后再试",                                                                                                                          \
      "Not enough recording buffer memory. Try again shortly.", "錄音快取記憶體不足，請稍後再試")                                                                                                                            \
    X(WB_TOKEN_NOT_SAVED, "设备尚未保存授权凭证", "No authorization credentials saved on the device", "裝置尚未儲存授權憑證")                                                                                      \
    X(WB_ONLINE_STATUS_INVALID, "服务没有返回有效的电脑在线状态",                                                                                                                          \
      "Service returned no valid computer connection status.", "服務沒有返回有效的電腦線上狀態")                                                                                                                             \
    X(WB_AUTH_STATUS_MISSING, "服务未返回设备授权状态", "Service returned no device authorization status.", "服務未返回裝置授權狀態")                                                                                \
    X(WB_SCAN_CANCELLED, "扫码请求已取消", "Scan request cancelled", "掃描 QR Code 請求已取消")                                                                                                                       \
    X(WB_RELINK_UNSUPPORTED, "服务暂不支持重新绑定，请联系管理员更新服务",                                                                                                                 \
      "Relinking is unavailable. Ask the administrator to update the service.", "服務暫不支援重新綁定，請聯絡管理員更新服務")                                                                                                            \
    X(WB_QR_RESPONSE_INVALID, "服务返回的扫码信息无效", "Service returned invalid scan information.", "服務返回的掃描 QR Code 資訊無效")                                                                                      \
    X(WB_AUTH_SAVE_FAILED, "无法保存设备授权，请释放存储空间后重试",                                                                                                                       \
      "Cannot save device authorization. Free storage space and retry.", "無法儲存裝置授權，請釋放儲存空間後重試")                                                                                                                   \
    X(WB_SCAN_SESSION_INVALID, "扫码会话无效，请刷新二维码", "Invalid scan session. Refresh the code.", "掃描 QR Code 會話無效，請重新整理 QR Code")                                                                                    \
    X(WB_AUTH_STATUS_INVALID, "服务返回的授权状态无效，请刷新二维码",                                                                                                                      \
      "Invalid authorization status. Refresh the code.", "服務返回的授權狀態無效，請重新整理 QR Code")                                                                                                                                   \
    X(WB_TOKEN_SAVE_FAILED, "授权成功但设备凭证保存失败，请重新进入应用重试",                                                                                                              \
      "Authorized, but credentials could not be saved. Reopen the app and retry.", "授權成功但裝置憑證儲存失敗，請重新開啟應用程式重試")                                                                                                         \
    X(WB_ENTER_QUESTION, "请先输入问题", "Enter a question first.", "請先輸入問題")                                                                                                                        \
    X(WB_QUESTION_INVALID, "问题过长或包含无效字符，请缩短后重试",                                                                                                                         \
      "Question is too long or contains invalid characters. Shorten it and retry.", "問題過長或包含無效字元，請縮短後重試")                                                                                                        \
    X(WB_AUTHORIZE_FIRST, "请先扫码登录并授权 WorkBuddy", "Scan to sign in and authorize WorkBuddy first.", "請先掃描 QR Code 登入並授權 WorkBuddy")                                                                                \
    X(WB_TEXT_MEMORY, "内存不足，暂时无法发送文字", "Not enough memory to send text.", "記憶體不足，暫時無法傳送文字")                                                                                                     \
    X(WB_MESSAGE_INVALID, "消息格式不正确，请更新服务后重试", "Invalid message format. Update the service and retry.", "訊息格式不正確，請更新服務後重試")                                                                     \
    X(WB_REQUEST_ID_INVALID, "电脑受理编号无效，无法自动读取回复",                                                                                                                         \
      "Invalid computer request ID. Cannot retrieve replies automatically.", "電腦受理編號無效，無法自動讀取回覆")                                                                                                               \
    X(WB_TOKEN_MISSING, "设备授权凭证缺失，请重新授权", "Authorization credentials are missing. Authorize again.", "裝置授權憑證缺失，請重新授權")                                                                         \
    X(WB_AUTO_REPLY_UNAVAILABLE, "自动回复接口尚不可用，请先更新Java服务；可点电脑消息手动查看",                                                                                           \
      "Automatic replies are unavailable. Update the Java service, or sync messages manually.", "自動回覆介面尚不可用，請先更新Java服務；可點電腦訊息手動檢視")                                                                                            \
    X(WB_AUTO_REPLY_MISMATCH, "自动回复数据与本次受理编号不匹配，请稍后手动查看电脑消息",                                                                                                  \
      "Reply does not match this request. Sync messages manually later.", "自動回覆資料與本次受理編號不相符，請稍後手動檢視電腦訊息")                                                                                                                  \
    X(WB_VOICE_RESPONSE_FORMAT, "实时语音响应格式异常", "Invalid live voice response format", "即時語音回應格式異常")                                                                                              \
    X(WB_VOICE_RESPONSE_INVALID, "实时语音响应无效", "Invalid live voice response", "即時語音回應無效")                                                                                                        \
    X(WB_VOICE_SESSION_MISMATCH, "实时语音会话编号不匹配", "Live voice session ID mismatch", "即時語音會話編號不相符")                                                                                               \
    X(WB_VOICE_RECOGNITION_FAILED, "实时语音识别失败，请重新说话", "Live voice recognition failed. Speak again.", "即時語音識別失敗，請重新說話")                                                                          \
    X(WB_VOICE_TEXT_INVALID, "实时识别文字为空、过长或顺序错误",                                                                                                                           \
      "Recognized text is empty, too long or out of order.", "即時識別文字為空、過長或順序錯誤")                                                                                                                               \
    X(WB_VOICE_VERSION, "实时语音协议版本不兼容，请更新Java服务",                                                                                                                          \
      "Incompatible live voice protocol. Update the Java service.", "即時語音協定版本不相容，請更新Java服務")                                                                                                                        \
    X(WB_VOICE_BUFFER_FAILED, "实时录音缓冲申请失败", "Cannot allocate live recording buffer", "即時錄音緩衝申請失敗")                                                                                             \
    X(WB_VOICE_NETWORK_HINT, "网络未连接，请重新连接后说话", "No network. Reconnect before speaking.", "網路未連線，請重新連線後說話")                                                                                     \
    X(WB_VOICE_CONNECTION_CREATE, "无法创建实时语音连接", "Cannot create live voice connection", "無法建立即時語音連線")                                                                                           \
    X(WB_VOICE_TRANSFER_FAILED, "实时语音传输异常，请重新说话", "Live voice transfer failed. Speak again.", "即時語音傳輸異常，請重新說話")                                                                                \
    X(WB_VOICE_CONNECTION_FAILED, "实时语音连接失败，请检查Java版本、WebSocket代理和设备授权",                                                                                             \
      "Live voice connection failed. Check the Java service version, WebSocket proxy and device authorization.", "即時語音連線失敗，請檢查Java版本、WebSocket代理和裝置授權")                                                                           \
    X(WB_VOICE_EARLY_END, "识别提前结束，指令未发送", "Recognition ended early. Request not sent.", "識別提前結束，指令未傳送")                                                                                        \
    X(WB_VOICE_DISCONNECTED, "语音连接中断，指令未发送，请重新说话",                                                                                                                       \
      "Voice disconnected. Request not sent. Speak again.", "語音連線中斷，指令未傳送，請重新說話")                                                                                                                                \
    X(WB_VOICE_READY_TIMEOUT, "等待语音服务就绪超时，请稍后重试",                                                                                                                          \
      "Voice service did not become ready in time. Try again shortly.", "等待語音服務就緒逾時，請稍後重試")                                                                                                                    \
    X(WB_VOICE_FINAL_TIMEOUT, "等待最终识别结果超时，请重新说话", "Final recognition result timed out. Speak again.", "等待最終識別結果逾時，請重新說話")                                                                      \
    X(WB_VOICE_OVERFLOW, "实时音频待发送缓冲已满，请检查网络后重试",                                                                                                                       \
      "Pending audio buffer is full. Check the network and retry.", "即時音訊待傳送緩衝已滿，請檢查網路後重試")                                                                                                                        \
    X(WB_VOICE_BUFFER_UNAVAILABLE, "实时录音缓冲不可用，请重新进入应用",                                                                                                                   \
      "Live recording buffer is unavailable. Reopen the app.", "即時錄音緩衝不可用，請重新開啟應用程式")                                                                                                                             \
    X(WB_VOICE_PACKET_INVALID, "录音数据无效，请重新进入应用", "Recording data is invalid. Reopen the app.", "錄音資料無效，請重新開啟應用程式")                                                                               \
    X(WB_VOICE_SEND_FAILED, "实时音频发送失败，请重新说话", "Live audio send failed. Speak again.", "即時音訊傳送失敗，請重新說話")                                                                                        \
    X(WB_AUDIO_CAPTURE_FAILED, "语音采集或编码失败，请重新说话", "Audio capture or encoding failed. Speak again.", "語音擷取或編碼失敗，請重新說話")                                                                         \
    X(WB_VOICE_TOO_SHORT, "录音不足半秒，请按住并说话更久",                                                                                                                                \
      "Recording is shorter than half a second. Hold and speak longer.", "錄音不足半秒，請按住並說話更久")                                                                                                                   \
    X(WB_VOICE_INCOMPLETE, "录音发送字节数不匹配，请重新说话",                                                                                                                             \
      "Sent audio byte count does not match the recording. Speak again.", "錄音傳送位元組數不相符，請重新說話")                                                                                                                  \
    X(WB_VOICE_FINISH_FAILED, "语音结束确认发送失败", "Cannot send end-of-voice confirmation", "語音結束確認傳送失敗")                                                                                             \
    X(WB_VOICE_CANCELLED, "本次语音已取消，指令未发送", "Voice cancelled. Request not sent.", "本次語音已取消，指令未傳送")                                                                                              \
    X(BOOK_BOOKMARK_LAYOUT_BUSY, "正文正在编排，请稍后添加书签", "Laying out text. Add the bookmark shortly.", "正文正在編排，請稍後新增書籤")                                                                             \
    X(BOOK_BOOKMARK_ADD_MEMORY, "内存不足，无法添加书签", "Not enough memory to add a bookmark", "記憶體不足，無法新增書籤")                                                                                           \
    X(BOOK_BOOKMARK_LOCATE_FAILED, "无法定位书签，请检查书籍是否发生变化",                                                                                                                 \
      "Cannot locate bookmark. Check whether the book has changed.", "無法定位書籤，請檢查書籍是否發生變化")                                                                                                                       \
    X(ASSISTANT_AI_PREFIX, "AI：", "AI: ", "AI：")                                                                                                                                                 \
    X(BOOK_BOOKMARK_IMAGE_SUFFIX, "（图片或章节页）", " (Image or chapter page)", "（圖片或章節頁）")                                                                                                          \
    X(BOOK_BOOKMARK_IMAGE, "图片或章节页", "Image or chapter page", "圖片或章節頁")                                                                                                                        \
    X(WIFI_DISABLED_RETRY, "Wi-Fi 已关闭，请打开 Wi-Fi 后重试", "Wi-Fi is off. Turn it on and try again.", "Wi-Fi 已關閉，請開啟 Wi-Fi 後重試")                                                                                 \
    X(AUDIO_INIT_FAILED, "音频初始化失败", "Audio initialization failed", "音訊初始化失敗")                                                                                                                  \
    X(SETTINGS_TEST_CAMERA_DETECTED, "已检测到", "Detected", "已偵測到")                                                                                                                               \
    X(SETTINGS_TEST_CAMERA_NOT_DETECTED, "未检测到", "Not detected", "未偵測到")                                                                                                                       \
    X(SETTINGS_TEST_CAMERA_SHOT, "拍照", "Capture", "拍照")                                                                                                                                        \
    X(SETTINGS_TEST_CAMERA_RESULT, "拍照结果", "Camera result", "拍照結果")                                                                                                                            \
    X(SETTINGS_TEST_CAPTURING, "拍照中…", "Capturing…", "拍照中…")                                                                                                                                    \
    X(SETTINGS_TEST_DETECTING, "检测中…", "Detecting…", "偵測中…")                                                                                                                                    \
    X(SETTINGS_TEST_TASK_CREATE_FAIL, "任务创建失败", "Task creation failed", "任務建立失敗")                                                                                                              \
    X(SETTINGS_TEST_CELL_EXT, "4G·外置", "4G·External", "4G·外接")                                                                                                                                    \
    X(SETTINGS_TEST_CELL_INT, "4G·内置", "4G·Internal", "4G·內建")                                                                                                                                    \
    X(SETTINGS_TEST_SCANNING, "扫描中…", "Scanning…", "掃描中…")                                                                                                                                      \
    X(SETTINGS_TEST_WIFI_CLOSE, "关闭", "Close", "關閉")                                                                                                                                           \
    X(SETTINGS_TEST_WIFI_COUNT_FMT, "共 %d 个网络", "%d network(s)", "共 %d 個網路")                                                                                                                       \
    X(SETTINGS_TEST_WIFI_FOUND_FMT, "发现 %d 个", "Found %d", "發現 %d 個")                                                                                                                              \
    X(SETTINGS_TEST_WIFI_NEARBY, "附近 WiFi", "Nearby Wi-Fi", "附近 WiFi")                                                                                                                              \
    X(SETTINGS_TEST_WIFI_NEXT, "下页", "Next", "下頁")                                                                                                                                             \
    X(SETTINGS_TEST_WIFI_NONE, "未发现网络", "No networks", "未發現網路")                                                                                                                                \
    X(SETTINGS_TEST_WIFI_PREV, "上页", "Prev", "上頁")                                                                                                                                             \
    X(SETTINGS_TEST_WIFI_RESCAN, "重扫", "Rescan", "重掃")                                                                                                                                         \
    X(SETTINGS_TEST_WIFI_SCANNING, "正在扫描…", "Scanning…", "正在掃描…")                                                                                                                               \
    X(SETTINGS_TEST_WIFI_SCAN_FAIL, "扫描失败", "Scan failed", "掃描失敗")                                                                                                                             \
    X(REGISTERING_NETWORK, "等待网络...", "Waiting for network...", "等待網路...")                                                                                                                        \
    X(SETTINGS_NET_CFUN0, "正在关闭射频…\nAT+CFUN=0", "RF off…\nAT+CFUN=0", "正在關閉射頻…\nAT+CFUN=0")                                                                                                                \
    X(SETTINGS_NET_CFUN0_FAIL, "AT+CFUN=0 执行失败", "AT+CFUN=0 failed", "AT+CFUN=0 執行失敗")                                                                                                                   \
    X(SETTINGS_NET_CFUN1, "正在重新搜网…\nAT+CFUN=1", "Searching network…\nAT+CFUN=1", "正在重新搜網…\nAT+CFUN=1")                                                                                                     \
    X(SETTINGS_NET_CFUN1_FAIL, "恢复4G通信失败，请重试或重启设备",                                                                                                                         \
      "Could not restore 4G. Retry or restart the device.", "重新啟用 4G 通訊失敗，請重試或重新啟動裝置")                                                                                                                                \
    X(SETTINGS_NET_CUR_DASH, "当前：--", "Current: --", "目前：--")                                                                                                                                    \
    X(SETTINGS_NET_ECSIMCFG_FAIL, "AT+ECSIMCFG 执行失败", "AT+ECSIMCFG failed", "AT+ECSIMCFG 執行失敗")                                                                                                            \
    X(SETTINGS_NET_MODE_4G, "4G 上网", "Cellular", "4G 上網")                                                                                                                                         \
    X(SETTINGS_NET_MODE_WIFI, "WiFi 上网", "Wi-Fi", "WiFi 上網")                                                                                                                                        \
    X(SETTINGS_NET_NOT_4G, "当前不在 4G 模式，无法切换", "Not in 4G mode, cannot switch", "目前不在 4G 模式，無法切換")                                                                                                  \
    X(SETTINGS_NET_NO_4G, "未检测到 4G 模块", "No 4G module", "未偵測到 4G 模組")                                                                                                                              \
    X(SETTINGS_NET_REBOOT_HINT, "切换连接方式后，设备将自动重启", "The device will restart after changing the connection mode.", "切換連線方式後，裝置將自動重新啟動")                                                        \
    X(SETTINGS_NET_SIM_EXT, "外置卡", "External SIM", "外接卡")                                                                                                                                      \
    X(SETTINGS_NET_SIM_INT, "内置卡", "Internal SIM", "內建卡")                                                                                                                                      \
    X(SETTINGS_NET_SIM_TASK_FAIL, "无法启动 SIM 切换任务", "Cannot start SIM switch task", "無法啟動 SIM 切換任務")                                                                                                 \
    X(SETTINGS_NET_SIM_TITLE, "SIM 卡", "SIM", "SIM 卡")                                                                                                                                             \
    X(SETTINGS_NET_SWITCHED_FMT, "已切换到%s", "Switched to %s", "已切換到%s")                                                                                                                           \
    X(SETTINGS_NET_SWITCH_SIM_CFUN0_FMT, "正在切换到%s…\nAT+CFUN=0", "Switching to %s…\nAT+CFUN=0", "正在切換到%s…\nAT+CFUN=0")                                                                                        \
    X(SETTINGS_NET_SWITCH_SIM_FMT, "正在切换到%s…\n%s", "Switching to %s…\n%s", "正在切換到%s…\n%s")                                                                                                            \
    X(SETTINGS_TEST_CELL_CANCELLED, "测试已取消", "Test cancelled", "測試已取消")                                                                                                                        \
    X(SETTINGS_TEST_CELL_CFUN0_FAIL, "CFUN=0失败", "CFUN=0 failed", "CFUN=0失敗")                                                                                                                        \
    X(SETTINGS_TEST_CELL_CFUN1_FAIL, "CFUN=1失败", "CFUN=1 failed", "CFUN=1失敗")                                                                                                                        \
    X(SETTINGS_TEST_CELL_LOSS_FMT, "丢包 %d/%d", "Loss %d/%d", "丟包 %d/%d")                                                                                                                             \
    X(SETTINGS_TEST_CELL_MODEM_NOT_READY, "模组未就绪", "Modem not ready", "模組未就緒")                                                                                                                 \
    X(SETTINGS_TEST_CELL_MODEM_NO_RESP, "模组无响应", "Modem no response", "模組無反應")                                                                                                                 \
    X(SETTINGS_TEST_CELL_NEED_4G, "需切到4G模式", "Switch to 4G mode", "需切到4G模式")                                                                                                                     \
    X(SETTINGS_TEST_CELL_NO_RESOURCE, "资源不足", "Out of resources", "資源不足")                                                                                                                      \
    X(SETTINGS_TEST_CELL_NO_SIM, "未检测到SIM卡", "No SIM detected", "未偵測到SIM卡")                                                                                                                       \
    X(SETTINGS_TEST_CELL_PING_CMD_FAIL, "PING命令失败", "PING command failed", "PING指令失敗")                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_FAIL, "PING失败", "PING failed", "PING失敗")                                                                                                                             \
    X(SETTINGS_TEST_CELL_PING_OK, "PING成功", "PING OK", "PING成功")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_PING_WAIT_TIMEOUT, "PING等待超时", "PING wait timeout", "PING等待逾時")                                                                                                           \
    X(SETTINGS_TEST_CELL_REG_REJECT, "网络注册被拒绝", "Registration rejected", "網路註冊被拒絕")                                                                                                            \
    X(SETTINGS_TEST_CELL_SEARCH_TIMEOUT, "搜网超时", "Network search timeout", "搜網逾時")                                                                                                             \
    X(SETTINGS_TEST_CELL_SIM_SWITCH_FAIL, "切换SIM失败", "SIM switch failed", "切換SIM失敗")                                                                                                              \
    X(SETTINGS_TEST_CELL_SLOT_FAIL, "SIM槽位未生效", "SIM slot not applied", "SIM槽位未生效")                                                                                                               \
    X(SETTINGS_TEST_CELL_TESTING, "测试中…", "Testing…", "測試中…")                                                                                                                                   \
    X(SETTINGS_TEST_CELL_TEST_FAIL, "测试失败", "Test failed", "測試失敗")                                                                                                                             \
    X(SETTINGS_TEST_CELL_WAIT_RESOURCE, "等待资源…", "Waiting for resources…", "等待資源…")                                                                                                             \
    X(SETTINGS_TEST_SIGNAL_BOARD_UNSUP, "板型不支持", "Board unsupported", "板型不支援")                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_FMT, "4G CSQ %2d", "4G CSQ %2d", "4G CSQ %2d")                                                                                                                       \
    X(SETTINGS_TEST_SIGNAL_CELL_CSQ_UNKNOWN, "4G CSQ 未知", "4G CSQ unknown", "4G CSQ 未知")                                                                                                              \
    X(SETTINGS_TEST_SIGNAL_CELL_UNAVAIL, "4G 不可用", "4G unavailable", "4G 不可用")                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_ICCID_TITLE, "ICCID：", "ICCID:", "ICCID：")                                                                                                                               \
    X(SETTINGS_TEST_SIGNAL_ICCID_UNKNOWN, "--", "--", "--")                                                                                                                                      \
    X(SETTINGS_TEST_SIGNAL_READING, "读取中…", "Reading…", "讀取中…")                                                                                                                                 \
    X(SETTINGS_TEST_SIGNAL_TITLE, "网络信号", "Signal", "網路訊號")                                                                                                                                    \
    X(SETTINGS_TEST_SIGNAL_WIFI_DISCONNECTED, "WiFi 未连接", "Wi-Fi disconnected", "WiFi 未連線")                                                                                                         \
    X(SETTINGS_TEST_SIGNAL_WIFI_READ_FAIL, "WiFi 读取失败", "Wi-Fi read failed", "WiFi 讀取失敗")                                                                                                           \
    X(SETTINGS_TEST_SIGNAL_WIFI_RSSI_FMT, "WiFi %d dBm", "Wi-Fi %d dBm", "WiFi %d dBm")                                                                                                                   \
    X(SWITCH_TO_4G_NETWORK, "切换到 4G...", "Switching to 4G...", "切換到 4G...")                                                                                                                          \
    X(SWITCH_TO_WIFI_NETWORK, "切换到 Wi-Fi...", "Switching to Wi-Fi...", "切換到 Wi-Fi...")                                                                                                                  \
    X(SETTINGS_TAB_LOG, "日志", "Logs", "日誌")                                                                                                                                                    \
    X(SETTINGS_LOG_ON, "开启", "On", "開啟")                                                                                                                                                       \
    X(SETTINGS_LOG_OFF, "关闭", "Off", "關閉")                                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR, "清除日志", "Clear logs", "清除日誌")                                                                                                                                        \
    X(SETTINGS_LOG_CLEARING, "正在清理…", "Clearing…", "正在清理…")                                                                                                                                     \
    X(SETTINGS_LOG_CLEAR_OK, "日志已清除", "Logs cleared", "日誌已清除")                                                                                                                                 \
    X(SETTINGS_LOG_CLEAR_FAIL, "清理失败，请检查SD卡或稍后重试", "Clear failed. Check SD card or try again.", "清理失敗，請檢查SD卡或稍後重試")                                                                              \
    X(SETTINGS_LOG_UPLOAD, "上传日志", "Upload logs", "上傳日誌")                                                                                                                                      \
    X(SETTINGS_LOG_CONNECTING_NET, "正在连接网络", "Connecting to network", "正在連線網路")                                                                                                                \
    X(SETTINGS_LOG_UPLOAD_COUNT_FMT, "已完成 %u，待上传 %u", "Completed %u, remaining %u", "已完成 %u，待上傳 %u")                                                                                                 \
    X(SETTINGS_LOG_UPLOADING, "正在上传日志", "Uploading logs", "正在上傳日誌")                                                                                                                            \
    X(SETTINGS_LOG_UPLOAD_OK, "日志上传成功", "Logs uploaded", "日誌上傳成功")                                                                                                                             \
    X(SETTINGS_LOG_UPLOAD_FAIL, "日志上传失败，请重试", "Upload failed. Please retry", "日誌上傳失敗，請重試")                                                                                                     \
    X(SETTINGS_LOG_UPLOAD_NO_FILE, "没有可上传的日志", "No logs to upload", "沒有可上傳的日誌")                                                                                                                \
    X(SETTINGS_LOG_CANCELLING, "正在取消，请稍候", "Cancelling, please wait", "正在取消，請稍候")                                                                                                              \
    X(SETTINGS_LOG_PREPARING, "正在准备日志", "Preparing logs", "正在準備日誌")                                                                                                                            \
    X(SETTINGS_LOG_SD_UNAVAILABLE, "SD卡不可用，请关闭虚拟U盘后重试", "SD unavailable. Disable USB disk and retry", "SD卡不可用，請關閉虛擬隨身碟後重試")                                                                        \
    X(SETTINGS_LOG_NO_MEMORY, "内存不足，请稍后重试", "Not enough memory. Please retry later", "記憶體不足，請稍後重試")                                                                                             \
    X(HOME_APP_TASK, "每日清单", "Tasks", "每日清單")                                                                                                                                                  \
    X(HOME_APP_BOOK, "阅读", "Books", "閱讀")                                                                                                                                                      \
    X(HOME_APP_WALLPAPER, "壁纸", "Walls", "桌布")                                                                                                                                                 \
    X(HOME_APP_CLOUD, "传输", "Transfer", "傳輸")                                                                                                                                                  \
    X(HOME_APP_SETTINGS, "设置", "Settings", "設定")                                                                                                                                               \
    X(HOME_DATE_PLACEHOLDER, "--月--日", "--/--", "--月--日")                                                                                                                                          \
    X(HOME_DATE_FMT, "%02d月%02d日", "%02d/%02d", "%02d月%02d日")                                                                                                                                          \
    X(HOME_DATE_SLASH_PLACEHOLDER, "----.-.--", "----.-.--", "----.-.--")                                                                                                                               \
    X(HOME_DATE_SLASH_FMT, "%d.%d.%d", "%d.%d.%d", "%d.%d.%d")                                                                                                                                         \
    X(HOME_WDAY_SUN, "周日", "Sun", "週日")                                                                                                                                                        \
    X(HOME_WDAY_MON, "周一", "Mon", "週一")                                                                                                                                                        \
    X(HOME_WDAY_TUE, "周二", "Tue", "週二")                                                                                                                                                        \
    X(HOME_WDAY_WED, "周三", "Wed", "週三")                                                                                                                                                        \
    X(HOME_WDAY_THU, "周四", "Thu", "週四")                                                                                                                                                        \
    X(HOME_WDAY_FRI, "周五", "Fri", "週五")                                                                                                                                                        \
    X(HOME_WDAY_SAT, "周六", "Sat", "週六")                                                                                                                                                        \
    X(BATTERY_NEED_CHARGE, "电量不足，请充电", "Low battery, please charge", "電量不足，請充電")                                                                                                               \
    X(BATTERY_SHUTTING_DOWN, "当前电量过低，即将关机", "Battery critically low. Shutting down.", "目前電量過低，即將關機")                                                                                           \
    X(BATTERY_LOW_VOLTAGE_SHUTTING_DOWN, "当前电池电压过低，即将关机",                                                                                                                     \
      "Battery voltage critically low. Shutting down.", "目前電池電壓過低，即將關機")                                                                                                                                    \
    X(COMMON_UNKNOWN, "未知", "Unknown", "未知")                                                                                                                                                   \
    X(POWERED_OFF, "已关机", "Powered off", "已關機")                                                                                                                                                \
    X(SETTINGS_TAB_NETWORK, "网络设置", "Network settings", "網路設定")                                                                                                                                \
    X(SETTINGS_TAB_THEME, "主题", "Theme", "主題")                                                                                                                                                 \
    X(SETTINGS_TAB_LANGUAGE, "语言", "Language", "語言")                                                                                                                                           \
    X(SETTINGS_TAB_HAPTIC, "震动", "Haptic", "震動")                                                                                                                                               \
    X(SETTINGS_CHARGING_CURRENT, "充电电流", "Charge current", "充電電流")                                                                                                                             \
    X(SETTINGS_CHARGING_FAILED, "设置失败，请重试", "Could not apply setting. Try again.", "設定失敗，請重試")                                                                                                 \
    X(SETTINGS_TAB_POWER, "电源", "Power", "電源")                                                                                                                                                 \
    X(SETTINGS_SCREEN_BLACK_DEPTH_TITLE, "黑色深度", "Black depth", "黑色深度")                                                                                                                        \
    X(SETTINGS_SCREEN_BLACK_DEPTH_DEFAULT, "默认", "Default", "預設")                                                                                                                              \
    X(SETTINGS_SCREEN_BLACK_DEPTH_MEDIUM, "中", "Medium", "中")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_STRONG, "强", "Strong", "強")                                                                                                                                  \
    X(SETTINGS_SCREEN_BLACK_DEPTH_HINT, "提高黑色深度可能影响屏幕寿命，并增加底色变化风险，建议优先使用默认档。",                                                                           \
      "Increasing black depth may affect display lifespan and cause background discoloration. Default is recommended.", "提高黑色深度可能影響螢幕壽命，並增加底色變化風險，建議優先使用預設等級。")                                                                   \
    X(SETTINGS_VCOM_UNKNOWN, "未知", "Unknown", "未知")                                                                                                                                            \
    X(SETTINGS_VCOM_WRITE_OK, "VCOM 写入成功", "VCOM saved", "VCOM 寫入成功")                                                                                                                               \
    X(SETTINGS_VCOM_READ_OK, "VCOM 读取成功", "VCOM read successfully", "VCOM 讀取成功")                                                                                                                    \
    X(SETTINGS_VCOM_WRITE_FAILED, "VCOM 写入失败，请检查蓝牙芯片", "VCOM write failed; check the Bluetooth chip", "VCOM 寫入失敗，請檢查藍牙晶片")                                                                          \
    X(SETTINGS_VCOM_READ_FAILED, "VCOM 读取失败，请检查蓝牙芯片", "VCOM read failed; check the Bluetooth chip", "VCOM 讀取失敗，請檢查藍牙晶片")                                                                            \
    X(SETTINGS_VCOM_INVALID, "值异常：VCOM 绝对值须为 1.0～3.0V，步进 10mv",                                                                                                               \
      "Abnormal value: VCOM magnitude must be 1.0–3.0V, in 10mv steps", "值異常：VCOM 絕對值須為 1.0～3.0V，步進 10mv")                                                                                                                    \
    X(SETTINGS_TEST_VCOM_QUERY, "查询", "Query", "查詢")                                                                                                                                           \
    X(SETTINGS_TEST_BT_VERSION, "VERSION", "VERSION", "VERSION")                                                                                                                                      \
    X(SETTINGS_TEST_SD_CAP_FMT, "已用 %.1fGB / 总计 %.1fGB", "Used %.1fGB / Total %.1fGB", "已用 %.1fGB / 總計 %.1fGB")                                                                                                 \
    X(SETTINGS_TEST_POWER_OFF, "关机", "Power off", "關機")                                                                                                                                        \
    X(SETTINGS_TEST_MARGIN, "UI调节", "UI adjustment", "UI調節")                                                                                                                                     \
    X(SETTINGS_SCREEN_MARGIN_TITLE, "UI 偏移（-20~20px）：即时生效并保存。",                                                                                                               \
      "UI offset (-20~20px): Applied and saved immediately.", "UI 偏移（-20~20px）：即時生效並儲存。")                                                                                                                              \
    X(SETTINGS_SCREEN_MARGIN_SET_OK, "设置成功", "Settings saved", "設定成功")                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RESET_OK, "恢复成功", "Defaults restored", "還原成功")                                                                                                                    \
    X(SETTINGS_SCREEN_MARGIN_SAVE_FAILED, "保存失败，请重试", "Could not save. Try again.", "儲存失敗，請重試")                                                                                                \
    X(SETTINGS_SCREEN_MARGIN_SET_DEFAULT, "设为默认", "Set as default", "設為預設")                                                                                                                    \
    X(SETTINGS_SCREEN_MARGIN_RESET, "恢复默认", "Restore defaults", "還原預設")                                                                                                                        \
    X(SETTINGS_SCREEN_MARGIN_VALUE_FMT, "当前值：%d", "Current value: %d", "目前值：%d")                                                                                                                 \
    X(SETTINGS_SCREEN_MARGIN_TOP, "上移", "Up", "上移")                                                                                                                                            \
    X(SETTINGS_SCREEN_MARGIN_BOTTOM, "下移", "Down", "下移")                                                                                                                                       \
    X(SETTINGS_SCREEN_MARGIN_LEFT, "左移", "Left", "左移")                                                                                                                                         \
    X(SETTINGS_SCREEN_MARGIN_RIGHT, "右移", "Right", "右移")                                                                                                                                       \
    X(SETTINGS_SCREEN_PAGE_EFFECT, "翻页效果", "Page transition", "翻頁效果")                                                                                                                          \
    X(SETTINGS_SCREEN_PAGE_WIPE, "推白翻页", "White wipe", "推白翻頁")                                                                                                                                 \
    X(SETTINGS_SCREEN_PAGE_DIRECT, "直接刷新", "Direct refresh", "直接重新整理")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_TITLE, "刷新模式", "Refresh mode", "重新整理模式")                                                                                                                           \
    X(SETTINGS_SCREEN_REFRESH_CLEAR, "清晰", "Clear", "清晰")                                                                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_CLEAR_HINT, "细节更清晰，残影更少。", "Sharper detail, less ghosting.", "細節更清晰，殘影更少。")                                                                                      \
    X(SETTINGS_SCREEN_REFRESH_BALANCED_HINT, "兼顾画质与速度，可能加重残影。",                                                                                                             \
      "Balanced quality and speed; may increase ghosting.", "兼顧畫質與速度，可能加重殘影。")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_BALANCED, "均衡", "Balanced", "均衡")                                                                                                                                \
    X(SETTINGS_SCREEN_REFRESH_FAST, "快速", "Fast", "快速")                                                                                                                                        \
    X(SETTINGS_SCREEN_REFRESH_FAST_HINT, "保留灰阶，响应更快；可能加重残影。",                                                                                                             \
      "Faster response with grayscale retained; may increase ghosting.", "保留灰階，反應更快；可能加重殘影。")                                                                                                                   \
    X(SETTINGS_TAB_FRONTLIGHT, "前光", "Frontlight", "前光")                                                                                                                                           \
    X(SETTINGS_TAB_CONVERSATION, "对话", "Chat", "對話")                                                                                                                                           \
    X(SETTINGS_TAB_BLUETOOTH, "蓝牙", "Bluetooth", "藍牙")                                                                                                                                         \
    X(SETTINGS_PAGER, "翻页器", "Page turner", "翻頁器")                                                                                                                                             \
    X(PAGER_SCANNING_SHORT, "正在扫描附近设备…", "Scanning nearby devices…", "正在掃描附近裝置…")                                                                                                               \
    X(PAGER_SAVING, "正在保存…", "Saving…", "正在儲存…")                                                                                                                                                \
    X(PAGER_AUTO, "自动连接翻页器", "Auto-connect page turner", "自動連線翻頁器")                                                                                                                            \
    X(PAGER_AUTO_HINT, "自动寻找附近翻页器，未找到时自动关闭",                                                                                                       \
      "Find nearby page turners automatically. Turns off if none is found.", "自動尋找附近翻頁器，未找到時自動關閉")                                                                                   \
    X(PAGER_AUTO_TIMEOUT, "无可用连接，自动连接已关闭。", "No available connection. Auto-connect is off.", "無可用連線，自動連線已關閉。")                                                                                 \
    X(PAGER_CURRENT, "当前连接", "Current connection", "目前連線")                                                                                                                                     \
    X(PAGER_NEARBY, "附近可用", "Nearby", "附近可用")                                                                                                                                                  \
    X(PAGER_AWAY, "不在附近", "Not nearby", "不在附近")                                                                                                                                                \
    X(PAGER_CONNECTED_TAG, "已连接", "Connected", "已連線")                                                                                                                                          \
    X(PAGER_CONNECTING_TAG, "连接中", "Connecting", "連線中")                                                                                                                                        \
    X(PAGER_FAILED_TAG, "连接失败", "Failed", "連線失敗")                                                                                                                                              \
    X(PAGER_NOT_NEARBY, "设备不在附近，请重新打开设备管理", "Device not nearby. Reopen Devices to scan again.", "裝置不在附近，請重新開啟裝置管理")                                                                                         \
    X(PAGER_SAVED_FMT, "已保存设备（%d）", "Saved devices (%d)", "已儲存裝置（%d）")                                                                                                                           \
    X(PAGER_UNSAVED_FMT, "附近未保存（%d）", "Nearby, not saved (%d)", "附近未儲存（%d）")                                                                                                                     \
    X(PAGER_NO_UNSAVED, "附近没有未保存的翻页器", "No new page turners nearby", "附近沒有未儲存的翻頁器")                                                                                                            \
    X(PAGER_LEARNING_FMT, "正在设置：%s", "Setting up: %s", "正在設定：%s")                                                                                                                                \
    X(SETTINGS_PAGER_MANAGE, "设备管理", "Devices", "裝置管理")                                                                                                                                        \
    X(SETTINGS_PAGER_CUSTOMIZE, "按键自定义", "Button mapping", "按鍵自訂")                                                                                                                            \
    X(SETTINGS_PAGER_NO_SAVED, "尚无已保存设备，点击附近翻页器连接后将自动保存。",                                                                                                         \
      "No saved devices. Connect a nearby page turner to save it.", "尚無已儲存裝置，點選附近翻頁器連線後將自動儲存。")                                                                                                                        \
    X(SETTINGS_PAGER_CONNECT, "连接", "Connect", "連線")                                                                                                                                           \
    X(SETTINGS_PAGER_FORGET, "忘记设备", "Forget device", "忘記裝置")                                                                                                                                  \
    X(SETTINGS_PAGER_FORGET_HINT, "忘记后将清除该设备的配对信息和按键设置。",                                                                                                              \
      "Forgetting this device removes its pairing information and button mappings.", "忘記後將清除該裝置的配對資訊和按鍵設定。")                                                                                                       \
    X(SETTINGS_PAGER_PREVIOUS, "上一页", "Previous page", "上一頁")                                                                                                                                  \
    X(SETTINGS_PAGER_NEXT, "下一页", "Next page", "下一頁")                                                                                                                                          \
    X(SETTINGS_PAGER_NEED_CONNECTION, "请先在设备管理中连接翻页器", "Connect a page turner in Devices first.", "請先在裝置管理中連線翻頁器")                                                                             \
    X(SETTINGS_PAGER_BINDING, "%s%s按键 %c", "%s%sButton %c", "%s%s按鍵 %c")                                                                                                                              \
    X(SETTINGS_PAGER_UNSET, "未设置", "Not set", "未設定")                                                                                                                                           \
    X(SETTINGS_PAGER_PAGE_HINT, "默认 A 上一页、B 下一页\n无需学习即可使用。",                                                                                                             \
      "Defaults: A previous, B next.\nLearning is optional.", "預設 A 上一頁、B 下一頁\n無需學習即可使用。")                                                                                                                              \
    X(SETTINGS_PAGER_PRESS, "请短按一次目标按键", "Tap the button you want to use.", "請短按一次目標按鍵")                                                                                                       \
    X(SETTINGS_PAGER_RELEARN, "重新学习", "Learn again", "重新學習")                                                                                                                                   \
    X(SETTINGS_PAGER_CLEAR, "清除绑定", "Clear mapping", "清除綁定")                                                                                                                                   \
    X(SETTINGS_PAGER_SAVE, "保存", "Save", "儲存")                                                                                                                                                 \
    X(SETTINGS_PAGER_SAVE_ERROR, "操作失败，请重试", "Operation failed. Try again.", "操作失敗，請重試")                                                                                                       \
    X(SETTINGS_PAGER_LEARNED, "已识别：按键 %c\n用于：%s%s", "Detected: button %c\nAction: %s%s", "已識別：按鍵 %c\n用於：%s%s")                                                                                          \
    X(SETTINGS_PAGER_REPLACE_HINT, "\n此按键原有的翻页绑定将被替换。",                                                                                                                     \
      "\nThis replaces the other page-turn mapping for this button.", "\n此按鍵原有的翻頁綁定將被替換。")                                                                                                                      \
    X(SETTINGS_PAGER_TIMEOUT, "未识别到按键，请重新学习", "No button detected. Try learning again.", "未識別到按鍵，請重新學習")                                                                                       \
    X(SETTINGS_PAGER_DISCONNECT, "断开连接", "Disconnect", "中斷連線")                                                                                                                                 \
    X(SETTINGS_PAGER_STARTING, "正在启用蓝牙…", "Starting Bluetooth…", "正在啟用藍牙…")                                                                                                                     \
    X(SETTINGS_PAGER_EMPTY, "未找到翻页器，请开启后重新扫描", "No page turner found. Turn it on and scan again.", "未找到翻頁器，請開啟後重新掃描")                                                                          \
    X(SETTINGS_TAB_TEST, "测试", "Test", "測試")                                                                                                                                                   \
    X(SETTINGS_TAB_ABOUT, "关于", "About", "關於")                                                                                                                                                 \
    X(SETTINGS_THEME_TITLE, "首页样式", "Home style", "首頁樣式")                                                                                                                                      \
    X(SETTINGS_THEME_PIXEL, "像素视界", "Pixel Vision", "畫素視界")                                                                                                                                    \
    X(HOME_PIXEL_TODAY, "今日事项", "Today", "今日事項")                                                                                                                                               \
    X(HOME_PIXEL_PENDING, "未完成", "Pending", "未完成")                                                                                                                                             \
    X(HOME_PIXEL_DAY_NOTE, "诸事皆宜", "A good day", "諸事皆宜")                                                                                                                                       \
    X(HOME_PIXEL_READ, "阅读", "Read", "閱讀")                                                                                                                                                     \
    X(HOME_PIXEL_NOTES, "便签", "Notes", "便籤")                                                                                                                                                   \
    X(SETTINGS_THEME_WHITE, "纯白背景", "White background", "純白背景")                                                                                                                                               \
    X(SETTINGS_THEME_GRAY, "网点灰底", "Dotted gray", "網點灰底")                                                                                                                                      \
    X(SETTINGS_THEME_BORDER, "黑色描边", "Black border", "黑色描邊")                                                                                                                                   \
    X(SETTINGS_THEME_SLASH, "斜切棋盘", "Slash grid", "斜切棋盤")                                                                                                                                      \
    X(SETTINGS_LANG_TITLE, "系统语言", "System language", "系統語言")                                                                                                                                         \
    X(SETTINGS_LANG_ZH_CN, "简体中文", "简体中文", "簡體中文")                                                                                                                                         \
    X(SETTINGS_LANG_EN_US, "English", "English", "English")                                                                                                                                           \
    X(SETTINGS_LANG_ZH_TW, "繁体中文", "繁體中文", "繁體中文")                                                                                                                                           \
    X(SETTINGS_HAPTIC_TITLE, "震动反馈", "Haptic feedback", "震動回饋")                                                                                                                                  \
    X(SETTINGS_HAPTIC_INTENSITY_TITLE, "震动强度", "Intensity", "震動強度")                                                                                                                      \
    X(SETTINGS_HAPTIC_WEAK, "弱", "Weak", "弱")                                                                                                                                                  \
    X(SETTINGS_HAPTIC_MEDIUM, "中", "Medium", "中")                                                                                                                                              \
    X(SETTINGS_HAPTIC_STRONG, "强", "Strong", "強")                                                                                                                                              \
    X(SETTINGS_POWER_SECONDS_FMT, "%d 秒", "%d s", "%d 秒") \
    X(SETTINGS_POWER_30_SEC, "30 秒", "30 s", "30 秒")                                                                                                                                              \
    X(SETTINGS_POWER_60_SEC, "60 秒", "60 s", "60 秒")                                                                                                                                              \
    X(SETTINGS_POWER_120_SEC, "120 秒", "120 s", "120 秒")                                                                                                                                           \
    X(SETTINGS_POWER_OFF_NEVER, "永不", "Never", "永不")                                                                                                                                           \
    X(SETTINGS_POWER_CPU_MODE_TITLE, "CPU 模式", "CPU mode", "CPU 模式") \
    X(SETTINGS_POWER_CPU_SAVING, "省电模式", "Power saving", "省電模式") \
    X(SETTINGS_POWER_CPU_NORMAL, "正常模式", "Normal", "正常模式") \
    X(SETTINGS_POWER_CPU_PERFORMANCE, "性能模式", "Performance", "效能模式") \
    X(SETTINGS_POWER_CPU_SAVING_HINT, "动态调节 CPU 频率，优先降低功耗，响应变慢。", \
      "Adjusts CPU frequency dynamically to reduce power consumption, with slower responses.", "動態調節 CPU 頻率，優先降低耗電，反應變慢。") \
    X(SETTINGS_POWER_CPU_NORMAL_HINT, "动态调节 CPU 频率，优先保证操作流畅。", \
      "Adjusts CPU frequency dynamically to prioritize smooth operation.", "動態調節 CPU 頻率，優先保證操作流暢。") \
    X(SETTINGS_POWER_CPU_PERFORMANCE_HINT, "CPU 持续以最高频率运行，响应更快，功耗更高。", \
      "Keeps the CPU at maximum frequency for faster responses and higher power consumption.", "CPU 持續以最高頻率執行，反應更快，耗電更高。") \
    X(SETTINGS_POWER_NET_GRACE_TITLE, "空闲保网", "Keep network when idle", "空閒保網")                                                                                                   \
    X(SETTINGS_POWER_NET_GRACE_HINT, "无联网需求后继续保持联网的时间",                                                                                                               \
      "Time to stay online after network access is no longer needed", "無連線需求後繼續保持連線的時間")                                                                                                                                  \
    X(SETTINGS_POWER_STANDBY_TITLE, "浅睡待机", "Light sleep", "淺睡待機")                                                                                                  \
    X(SETTINGS_POWER_STANDBY_HINT, "无操作 %s 后进入浅睡待机", "Enters light sleep after %s of inactivity", "無操作 %s 後進入淺睡待機")                                                                      \
    X(SETTINGS_POWER_OFF_TITLE, "待机自动关机", "Power off in standby", "待機自動關機")                                                                                                 \
    X(SETTINGS_POWER_30_MIN, "30 分钟", "30 min", "30 分鐘") \
    X(SETTINGS_POWER_1_HOUR, "1 小时", "1 hour", "1 小時") \
    X(SETTINGS_POWER_3_HOURS, "3 小时", "3 hours", "3 小時") \
    X(SETTINGS_POWER_24_HOURS, "24 小时", "24 hours", "24 小時") \
    X(SETTINGS_POWER_OFF_HINT, "待机累计达到时长后自动关机", "Powers off after the total time in standby", "待機累計達到時長後自動關機") \
    X(SETTINGS_CONV_TITLE, "语音播报", "Voice playback", "語音播報")                                                                                                                                   \
    X(SETTINGS_CONV_PARSE_FAIL, "响应解析失败", "Response parse failed", "回應解析失敗")                                                                                                                   \
    X(SETTINGS_CONV_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗")                                                                                                                            \
    X(SETTINGS_CONV_MISSING_ENABLED, "缺少 enabled", "Missing enabled", "缺少 enabled")                                                                                                                    \
    X(SETTINGS_CONV_NO_NETWORK, "无网络", "No network", "無網路")                                                                                                                                    \
    X(SETTINGS_CONV_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗")                                                                                                                        \
    X(SETTINGS_CONV_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒")                                                                                                                      \
    X(SETTINGS_CONV_ENABLING, "正在开启…", "Enabling…", "正在開啟…")                                                                                                                                    \
    X(SETTINGS_CONV_DISABLING, "正在关闭…", "Disabling…", "正在關閉…")                                                                                                                                  \
    X(SETTINGS_CONV_BUSY, "忙，请稍候", "Busy, please wait", "忙，請稍候")                                                                                                                               \
    X(SETTINGS_CONV_CONNECTING, "连接网络…", "Connecting…", "連線網路…")                                                                                                                                \
    X(SETTINGS_CONV_SAVING_REBOOT, "正在保存，设备将重启…", "Saving. The device will restart…", "正在儲存，裝置將重新啟動…")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_TITLE, "小智服务器地址", "Xiaozhi server address", "小智伺服器位址")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_SECTION_HINT, "服务器地址仅用于小智服务；留空使用小智官方云端。", "The server address applies to Xiaozhi only; leave it empty to use the Xiaozhi cloud.", "伺服器位址僅用於小智服務；留空使用小智官方雲端。")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_HINT, "输入自建服务器地址，示例：http://192.168.1.10:8003/xiaozhi/ota/；留空使用小智官方云端。点击勾选键后确认。", "Enter your self-hosted server address, e.g. http://192.168.1.10:8003/xiaozhi/ota/ — leave empty for the Xiaozhi cloud. Tap the checkmark to review.", "輸入自架伺服器位址，範例：http://192.168.1.10:8003/xiaozhi/ota/；留空使用小智官方雲端。點選勾選鍵後確認。")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_INVALID, "地址无效：须以 http:// 或 https:// 开头且包含主机", "Invalid address: it must start with http:// or https:// and include a host", "位址無效：須以 http:// 或 https:// 開頭且包含主機")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_CONFIRM_FMT, "保存后设备将重启并连接：\n%s\n是否继续？", "The device will restart and connect to:\n%s\nContinue?", "儲存後裝置將重新啟動並連線：\n%s\n是否繼續？")                                                                                                                                \
    X(SETTINGS_CONV_XZ_URL_CONFIRM, "确认保存", "Save", "確認儲存")                                                                                                                                \
    X(SETTINGS_STORAGE_PC_BUSY, "内存卡：电脑占用中", "SD: in use by PC", "記憶體卡：電腦佔用中")                                                                                                                  \
    X(SETTINGS_STORAGE_INSERTED, "内存卡：已插入", "SD: inserted", "記憶體卡：已插入")                                                                                                                         \
    X(SETTINGS_STORAGE_MISSING, "内存卡：未检测到", "SD: not detected", "記憶體卡：未偵測到")                                                                                                                    \
    X(SETTINGS_STORAGE_CAP_DASH, "容量：—", "Capacity: —", "容量：—")                                                                                                                                 \
    X(SETTINGS_STORAGE_CAP_EXPORT, "容量：导出中，停用后可查看", "Capacity: exporting; disable to view", "容量：匯出中，停用後可檢視")                                                                                   \
    X(SETTINGS_STORAGE_CAP_FMT, "已用 %.1fGB / 总计 %.1fGB", "Used %.1fGB / Total %.1fGB", "已用 %.1fGB / 總計 %.1fGB")                                                                                                          \
    X(SETTINGS_STORAGE_CAP_FAIL, "容量：读取失败", "Capacity: read failed", "容量：讀取失敗")                                                                                                                \
    X(SETTINGS_STORAGE_USB_OFF, "停用模拟 U 盘", "Disable USB disk", "停用模擬隨身碟")                                                                                                                       \
    X(SETTINGS_STORAGE_USB_ON, "启用模拟 U 盘", "Enable USB disk", "啟用模擬隨身碟")                                                                                                                         \
    X(SETTINGS_STORAGE_USB_DISABLED, "当前固件未启用模拟 U 盘", "USB disk not enabled in this firmware", "目前韌體未啟用模擬隨身碟")                                                                                   \
    X(SETTINGS_STORAGE_USB_HINT_IDLE, "启用后电脑可以将本机识别为U盘",                                                                                                                     \
      "After enabling, a PC can see this device as a USB drive", "啟用後電腦可以將本機識別為隨身碟")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_SWITCHING, "正在切换，请稍候…", "Switching, please wait…", "正在切換，請稍候…")                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLING, "正在启用模拟 U 盘…", "Enabling USB disk…", "正在啟用模擬隨身碟…")                                                                                                      \
    X(SETTINGS_STORAGE_USB_HINT_DISABLING, "正在停用模拟 U 盘…", "Disabling USB disk…", "正在停用模擬隨身碟…")                                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST, "已启用，请在电脑访问，\n停用前请先弹出",                                                                                                            \
      "Enabled, open it on the PC\nEject before turning it off", "已啟用，請在電腦訪問，\n停用前請先彈出")                                                                                                                           \
    X(SETTINGS_STORAGE_USB_HINT_LOCAL, "已启用，主机未占用；点停用恢复 USB 调试",                                                                                                          \
      "Enabled — host idle; disable to restore USB debug", "已啟用，主機未佔用；點選停用可還原 USB 除錯")                                                                                                                                 \
    X(SETTINGS_STORAGE_USB_HINT_ENABLE_FAIL, "启用失败，请检查 USB 线并重试",                                                                                                              \
      "Enable failed — check USB cable and retry", "啟用失敗，請檢查 USB 線並重試")                                                                                                                                         \
    X(SETTINGS_STORAGE_USB_HINT_DISABLE_FAIL, "停用失败，请先在电脑上弹出 U 盘",                                                                                                           \
      "Disable failed — eject the disk on PC first", "停用失敗，請先在電腦上彈出隨身碟")                                                                                                                                       \
    X(SETTINGS_STORAGE_USB_HINT_NO_SD, "未检测到内存卡", "No SD card detected", "未偵測到記憶體卡")                                                                                                            \
    X(SETTINGS_STORAGE_USB_HINT_FORMAT, "内存卡需要格式化 (FAT32)", "SD card needs formatting (FAT32)", "記憶體卡需要格式化 (FAT32)")                                                                                    \
    X(SETTINGS_STORAGE_USB_HINT_HOST_BUSY, "操作失败，请先在电脑上弹出 U 盘", "Failed — eject the disk on PC first", "操作失敗，請先在電腦上彈出隨身碟")                                                                       \
    X(BT_MODE_TITLE, "模式切换", "Mode selection", "模式切換")                                                                                                                                         \
    X(BT_NAME_TITLE, "蓝牙名称", "Bluetooth name", "藍牙名稱")                                                                                                                                         \
    X(BT_RESET_TITLE, "蓝牙复位", "Bluetooth reset", "藍牙重設")                                                                                                                                       \
    X(BT_RESET_ACTION, "点击复位蓝牙芯片", "Tap to reset Bluetooth chip", "點選重設藍牙晶片")                                                                                                                  \
    X(BT_CURRENT_MODE, "当前模式", "Current mode", "目前模式")                                                                                                                                         \
    X(BT_MODE1_DESC, "使用本机麦克风和扬声器", "Use the built-in microphone and speaker", "使用本機麥克風和喇叭")                                                                                                  \
    X(BT_MODE2_DESC, "连接蓝牙音箱或耳机播放声音", "Play audio through a Bluetooth speaker or headset", "連線藍牙音箱或耳機播放聲音")                                                                                    \
    X(BT_MODE3_DESC, "接收手机等设备播放的声音", "Receive audio played by a phone or other device", "接收手機等裝置播放的聲音")                                                                                        \
    X(BT_MODE5_DESC, "向连接设备发送按键和语音", "Send keystrokes and voice to the connected device", "向連線裝置傳送按鍵和語音")                                                                                      \
    X(BT_NAME_EDIT_HINT, "输入新名称，点击勾选键后确认修改。",                                                                                                                             \
      "Enter a new name, then tap the checkmark to review the change.", "輸入新名稱，點選勾選鍵後確認修改。")                                                                                                                    \
    X(BT_NAME_CONFIRM_FMT, "是否将蓝牙名称修改为“%s”？\n模块将重启约 700 ms，当前连接会中断。",                                                                                            \
      "Change Bluetooth name to “%s”?\nThe module will restart (~700 ms) and disconnect.", "是否將藍牙名稱修改為「%s」？\n模組將重新啟動約 700 ms，目前連線會中斷。")                                                                                                 \
    X(BT_NAME_CONFIRM, "确认修改", "Confirm change", "確認修改")                                                                                                                                       \
    X(BT_NAME_RESTARTING, "名称已发送，蓝牙正在重启", "Name sent; Bluetooth restarting", "名稱已傳送，藍牙正在重新啟動")                                                                                                   \
    X(BT_NAME_FAILED, "名称操作失败，请重试", "Name operation failed; try again", "名稱操作失敗，請重試")                                                                                                          \
    X(BT_NAME_INVALID, "名称需为 1～63 字节，不能含控制字符", "Use 1–63 bytes without control characters", "名稱需為 1～63 位元組，不能含控制字元")                                                                                 \
    X(BT_MODE1, "本机音频", "Local audio", "本機音訊")                                                                                                                                                 \
    X(BT_MODE2, "蓝牙发送", "Bluetooth transmit", "藍牙傳送")                                                                                                                                          \
    X(BT_MODE3, "蓝牙接收", "Bluetooth receive", "藍牙接收")                                                                                                                                           \
    X(BT_MODE5, "蓝牙键盘与语音", "Bluetooth keyboard & voice", "藍牙鍵盤與語音")                                                                                                                            \
    X(BT_MODE5_SET, "模式5：请在电脑配对并选择蓝牙麦克风", "Mode 5: pair on PC and select Bluetooth mic", "模式5：請在電腦配對並選擇藍牙麥克風")                                                                                  \
    X(BT_SWITCH_MODE5, "切换模式5...", "Switching to mode 5...", "切換模式5...")                                                                                                                           \
    X(BT_HID_TITLE, "HID 快捷键测试", "HID shortcut test", "HID 快捷鍵測試")                                                                                                                                 \
    X(BT_AUDIO_DEVICES, "蓝牙设备管理", "Bluetooth device manager", "藍牙裝置管理")                                                                                                                        \
    X(BT_HID_HINT, "先在电脑配对 HID，再打开空白文本框测试。单击按钮发送一次按键，按住 Alt 可测试长按。",                                                                                  \
      "Pair HID on your PC, then test in a blank text field. Click buttons send one keystroke; hold Alt to test a held key.", "先在電腦配對 HID，再開啟空白文字框測試。單擊按鈕傳送一次按鍵，按住 Alt 可測試長按。")                                                              \
    X(BT_HID_ENTER, "回车", "Enter", "回車")                                                                                                                                                       \
    X(BT_HID_LEFT, "左方向键", "Left", "左方向鍵")                                                                                                                                                     \
    X(BT_HID_RIGHT, "右方向键", "Right", "右方向鍵")                                                                                                                                                   \
    X(BT_HID_RELEASE, "释放全部", "Release all", "釋放全部")                                                                                                                                           \
    X(BT_HID_HOLD_ALT, "按住 Alt", "Hold Alt", "按住 Alt")                                                                                                                                             \
    X(BT_HID_SPACE, "空格", "Space", "空格")                                                                                                                                                       \
    X(BT_HID_TAB, "制表键", "Tab", "製表鍵")                                                                                                                                                         \
    X(BT_HID_ESC, "退出键", "Esc", "退出鍵")                                                                                                                                                         \
    X(BT_HID_BACKSPACE, "退格", "Backspace", "退格")                                                                                                                                               \
    X(BT_HID_DELETE, "删除", "Delete", "刪除")                                                                                                                                                     \
    X(BT_HID_UP, "上方向键", "Up", "上方向鍵")                                                                                                                                                         \
    X(BT_HID_DOWN, "下方向键", "Down", "下方向鍵")                                                                                                                                                     \
    X(BT_HID_READY, "请在电脑确认按键效果", "Check keystrokes on your PC", "請在電腦確認按鍵效果")                                                                                                                 \
    X(BT_HID_WAITING, "已发送，等待蓝牙模块响应", "Sent; waiting for Bluetooth response", "已傳送，等待藍牙模組回應")                                                                                                  \
    X(BT_HID_SUBMITTED, "已提交按键请求，请在电脑确认效果", "Key request submitted; check the PC", "已提交按鍵請求，請在電腦確認效果")                                                                                         \
    X(BT_HID_INVALID, "快捷键参数错误", "Invalid shortcut parameters", "快捷鍵參數錯誤")                                                                                                                     \
    X(BT_HID_DISCONNECTED, "HID 未连接，请先在电脑配对并连接", "HID disconnected; pair and connect on PC", "HID 未連線，請先在電腦配對並連線")                                                                                 \
    X(BT_HID_SEND_FAILED, "快捷键发送失败，请重试", "Could not send shortcut; try again", "快捷鍵傳送失敗，請重試")                                                                                                  \
    X(BT_HID_NEED_MODE5, "请先切换到模式5", "Switch to mode 5 first", "請先切換到模式5")                                                                                                                      \
    X(BT_SELECT_MODE, "请选择蓝牙模式", "Select a Bluetooth mode", "請選擇藍牙模式")                                                                                                                         \
    X(BT_MUSIC_BTN, "音乐模式", "Music", "音樂模式")                                                                                                                                                   \
    X(BT_CALL_BTN, "通话模式", "Call", "通話模式")                                                                                                                                                     \
    X(BT_MODE1_SET, "模式1 已设置", "Mode 1 set", "模式1 已設定")                                                                                                                                          \
    X(BT_MODE2_SET, "模式2 已设置，可扫描设备", "Mode 2 set, ready to scan", "模式2 已設定，可掃描裝置")                                                                                                               \
    X(BT_MODE3_SET, "模式3 已设置", "Mode 3 set", "模式3 已設定")                                                                                                                                          \
    X(BT_SCANNING, "正在扫描...", "Scanning...", "正在掃描...")                                                                                                                                           \
    X(BT_FOUND_FMT, "发现设备: %s", "Found: %s", "發現裝置: %s")                                                                                                                                           \
    X(BT_SCAN_DONE_FMT, "扫描完成，共 %d 个设备", "Scan done, %d device(s)", "掃描完成，共 %d 個裝置")                                                                                                               \
    X(BT_CONNECTING, "正在连接...", "Connecting...", "正在連線...")                                                                                                                                       \
    X(BT_CONNECT_OK, "连接成功", "Connected", "連線成功")                                                                                                                                              \
    X(BT_CONNECT_TIMEOUT, "连接失败 (超时)", "Connect failed (timeout)", "連線失敗 (逾時)")                                                                                                                   \
    X(BT_CALL_MODE_SCO, "通话模式 (SCO 已建立)", "Call mode (SCO up)", "通話模式 (SCO 已建立)")                                                                                                                     \
    X(BT_MUSIC_MODE_SCO, "音乐模式 (SCO 已断开)", "Music mode (SCO down)", "音樂模式 (SCO 已中斷)")                                                                                                                 \
    X(BT_SWITCH_MODE1, "切换模式1...", "Switching to mode 1...", "切換模式1...")                                                                                                                           \
    X(BT_SWITCH_MODE2, "切换模式2...", "Switching to mode 2...", "切換模式2...")                                                                                                                           \
    X(BT_SWITCH_MODE3, "切换模式3...", "Switching to mode 3...", "切換模式3...")                                                                                                                           \
    X(BT_UART_NOT_INIT, "UART 未初始化", "UART not initialized", "UART 未初始化")                                                                                                                           \
    X(BT_SWITCH_CALL, "切换通话模式...", "Switching to call mode...", "切換通話模式...")                                                                                                                      \
    X(BT_SWITCH_MUSIC, "切换音乐模式...", "Switching to music mode...", "切換音樂模式...")                                                                                                                    \
    X(BT_PWR_RESET_OK, "蓝牙电源已复位", "BT power reset", "藍牙電源已重設")                                                                                                                                 \
    X(BT_PWR_RESETTING, "正在复位，请稍候...", "Resetting, please wait...", "正在重設，請稍候...")                                                                                                                \
    X(BT_PWR_RESET_RECONNECT, "已复位，正在重新连接...", "Reset complete, reconnecting...", "已重設，正在重新連線...")                                                                                                \
    X(BT_PWR_RESET_FAILED, "复位失败，请重试", "Reset failed, please retry", "重設失敗，請重試")                                                                                                               \
    X(BT_NEED_MODE2, "请先切换到模式2", "Switch to mode 2 first", "請先切換到模式2")                                                                                                                          \
    X(BT_SCAN_START, "开始扫描...", "Starting scan...", "開始掃描...")                                                                                                                                    \
    X(BT_NEED_CONNECT, "请先连接蓝牙设备", "Connect a Bluetooth device first", "請先連線藍牙裝置")                                                                                                             \
    X(SETTINGS_FRONTLIGHT_TITLE, "前光", "Frontlight", "前光")                                                                                                                                     \
    X(SETTINGS_FRONTLIGHT_COOL, "冷光", "Cool", "冷光")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_WARM, "暖光", "Warm", "暖光")                                                                                                                                            \
    X(SETTINGS_FRONTLIGHT_BOTH, "双色", "Dual", "雙色")                                                                                                                                   \
    X(SETTINGS_FRONTLIGHT_OFF, "关闭", "Off", "關閉")                                                                                                                                              \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_FMT, "亮度：%d", "Brightness: %d", "亮度：%d")                                                                                                                    \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_DEC, "-", "-", "-")                                                                                                                                        \
    X(SETTINGS_FRONTLIGHT_BRIGHTNESS_INC, "+", "+", "+")                                                                                                                                        \
    X(SETTINGS_ABOUT_MODEL, "设备型号", "Device model", "裝置型號")                                                                                                                                    \
    X(SETTINGS_ABOUT_CHIP, "芯片型号", "Chip", "晶片型號")                                                                                                                                             \
    X(SETTINGS_ABOUT_CORES, "CPU 核心", "CPU cores", "CPU 核心")                                                                                                                                       \
    X(SETTINGS_ABOUT_CORES_FMT, "%u 核", "%u cores", "%u 核")                                                                                                                                       \
    X(OTA_CHECK_FAILED, "检测失败，请检查网络后重试", "Check failed. Check network and retry.", "偵測失敗，請檢查網路後重試")                                                                                            \
    X(OTA_ALREADY_LATEST, "当前已是最新版本", "Firmware is up to date", "目前已是最新版本")                                                                                                                    \
    X(SETTINGS_ABOUT_FW, "固件版本", "Firmware version", "韌體版本")                                                                                                                                   \
    X(SETTINGS_ABOUT_FW_VER_FMT, "v%s", "v%s", "v%s")                                                                                                                                             \
    X(SETTINGS_ABOUT_BUILD, "编译时间", "Build time", "編譯時間")                                                                                                                                      \
    X(SETTINGS_ABOUT_MAC, "MAC 地址", "MAC", "MAC 位址")                                                                                                                                               \
    X(SETTINGS_ABOUT_FLASH, "Flash 容量", "Flash", "Flash 容量")                                                                                                                                         \
    X(SETTINGS_ABOUT_PSRAM, "PSRAM 总大小", "PSRAM", "PSRAM 總大小")                                                                                                                                       \
    X(SETTINGS_ABOUT_NONE, "无", "None", "無")                                                                                                                                                   \
    X(SETTINGS_TEST_AUTO, "自动测试", "Auto test", "自動測試")                                                                                                                                         \
    X(SETTINGS_TEST_TOUCH, "触摸测试", "Touch test", "觸控測試")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY, "电池测试", "Battery test", "電池測試")                                                                                                                                   \
    X(SETTINGS_TEST_AGING, "老化测试", "Aging test", "老化測試")                                                                                                                                       \
    X(SETTINGS_TEST_OK, "正常", "OK", "正常")                                                                                                                                                      \
    X(SETTINGS_TEST_FAIL, "失败", "Failed", "失敗")                                                                                                                                                \
    X(SETTINGS_TEST_NOT_DETECTED, "未检测到", "Not found", "未偵測到")                                                                                                                                 \
    X(SETTINGS_TEST_READ_FAIL, "读取失败", "Read failed", "讀取失敗")                                                                                                                                  \
    X(SETTINGS_TEST_SDCARD, "SD卡", "SD card", "SD卡")                                                                                                                                             \
    X(SETTINGS_TEST_SD_MOUNT_FAIL, "未插卡/挂载失败", "No card / mount fail", "未插卡/掛載失敗")                                                                                                              \
    X(SETTINGS_TEST_AUDIO_TITLE, "音频", "Audio", "音訊")                                                                                                                                          \
    X(SETTINGS_TEST_AUDIO_HOLD, "按住说话", "Hold to talk", "按住說話")                                                                                                                                \
    X(SETTINGS_TEST_AUDIO_RECORDING, "录音中…", "Recording…", "錄音中…")                                                                                                                              \
    X(SETTINGS_TEST_AUDIO_CONFIRM, "录音、喇叭是否正常？", "Mic and speaker OK?", "錄音、喇叭是否正常？")                                                                                                          \
    X(SETTINGS_TEST_YES, "是", "Yes", "是")                                                                                                                                                      \
    X(SETTINGS_TEST_NO, "否", "No", "否")                                                                                                                                                        \
    X(RECORD_PLAYING, "播放中…", "Playing…", "播放中…")                                                                                                                                               \
    X(SETTINGS_TEST_CAMERA, "摄像头", "Camera", "相機")                                                                                                                                            \
    X(SETTINGS_TEST_BACK, "返回", "Back", "返回")                                                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_HINT, "SOC: 3.30~4.30V; ≥4.30需稳30s→100%", "SOC: 3.30~4.30V; ≥4.30 hold 30s→100%", "SOC: 3.30~4.30V; ≥4.30需穩30s→100%")                                                                            \
    X(SETTINGS_TEST_BATTERY_GAUGE, "电量计", "Fuel gauge", "電量計")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_SOC_SMOOTH, "电量(平滑)", "SOC (smooth)", "電量(平滑)")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_SOC_RAW, "电量(瞬时)", "SOC (instant)", "電量(瞬時)")                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VOLT, "电压", "Voltage", "電壓")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_VOLT_RANGE, "电压波动", "Voltage swing", "電壓波動")                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_CURR, "电流", "Current", "電流")                                                                                                                                       \
    X(SETTINGS_TEST_BATTERY_GAUGE_STAT, "表计状态", "Gauge state", "表計狀態")                                                                                                                         \
    X(SETTINGS_TEST_BATTERY_CHARGING, "充电中", "Charging", "充電中")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_DISCHARGING, "放电中", "Discharging", "放電中")                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_IDLE_LOAD, "空载", "Idle", "空載")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_VBUS, "VBUS", "VBUS", "VBUS")                                                                                                                                          \
    X(SETTINGS_TEST_BATTERY_CHIP_CHG, "芯片充电", "Chip charge", "晶片充電")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_CHG_EN, "充电使能", "Charge enable", "充電使能")                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_ICHG, "设定电流", "Charge current", "設定電流")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_VREG, "截止电压", "Charge voltage", "截止電壓")                                                                                                                            \
    X(SETTINGS_TEST_BATTERY_MATCH, "一致性", "Consistency", "一致性")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_NOT, "未充电/已满", "Not charging / full", "未充電/已滿")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_CHG_CC, "涓流/预充/CC", "Trickle/pre/CC", "涓流/預充/CC")                                                                                                                      \
    X(SETTINGS_TEST_BATTERY_CHG_CV, "恒压降流", "CV taper", "恆壓降流")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_CHG_TOPOFF, "Top-off", "Top-off", "Top-off")                                                                                                                              \
    X(SETTINGS_TEST_BATTERY_EN_ON, "开", "On", "開")                                                                                                                                             \
    X(SETTINGS_TEST_BATTERY_EN_OFF, "关", "Off", "關")                                                                                                                                           \
    X(SETTINGS_TEST_BATTERY_VBUS_NONE, "无输入", "No input", "無輸入")                                                                                                                               \
    X(SETTINGS_TEST_BATTERY_VBUS_SDP, "USB SDP", "USB SDP", "USB SDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_CDP, "USB CDP", "USB CDP", "USB CDP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_DCP, "USB DCP", "USB DCP", "USB DCP")                                                                                                                                \
    X(SETTINGS_TEST_BATTERY_VBUS_UNK_ADP, "未知适配器", "Unknown adapter", "未知介面卡")                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_NONSTD, "非标适配器", "Non-std adapter", "非標介面卡")                                                                                                                  \
    X(SETTINGS_TEST_BATTERY_VBUS_OTG, "OTG", "OTG", "OTG")                                                                                                                                        \
    X(SETTINGS_TEST_BATTERY_VBUS_ADP, "适配器", "Adapter", "介面卡")                                                                                                                                 \
    X(SETTINGS_TEST_BATTERY_VBUS_UNKNOWN_IN, "有输入(未识别)", "Input (unknown)", "有輸入(未識別)")                                                                                                          \
    X(SETTINGS_TEST_BATTERY_MATCH_OK, "一致", "Match", "一致")                                                                                                                                     \
    X(SETTINGS_TEST_BATTERY_MATCH_DPDM, "一致(DPDM关)", "Match (DPDM off)", "一致(DPDM關)")                                                                                                                \
    X(SETTINGS_TEST_BATTERY_MISMATCH_CHIP, "芯片在充/表计否", "Chip chg / gauge no", "晶片在充/表計否")                                                                                                       \
    X(SETTINGS_TEST_BATTERY_MISMATCH_GAUGE, "表计在充/芯片否", "Gauge chg / chip no", "表計在充/晶片否")                                                                                                      \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_CHG, "有输入未在充", "Input, not charging", "有輸入未在充")                                                                                                        \
    X(SETTINGS_TEST_BATTERY_MISMATCH_NO_IN, "无输入却在充?", "No input but charging?", "無輸入卻在充?")                                                                                                     \
    X(SETTINGS_TEST_AGING_NO_WALLPAPER, "暂无壁纸", "No wallpaper", "尚無桌布")                                                                                                                         \
    X(SETTINGS_TEST_AGING_SD_FILE_READ, "壁纸文件读取失败，请检查 SD 卡", "Cannot read wallpaper file. Check SD card.", "桌布檔案讀取失敗，請檢查 SD 卡")                                                                     \
    X(SETTINGS_TEST_AGING_SD_IMAGE_INVALID, "壁纸损坏或不完整，请更换图片", "Image damaged or incomplete. Replace wallpaper.", "桌布損壞或不完整，請更換圖片")                                                             \
    X(SETTINGS_TEST_AGING_SD_IMAGE_UNSUPPORTED, "壁纸格式或尺寸不支持，请更换图片", "Format or size unsupported. Replace wallpaper.", "桌布格式或尺寸不支援，請更換圖片")                                                       \
    X(SETTINGS_TEST_AGING_SD_DECODE, "壁纸解码失败，请更换图片后重试", "Cannot decode wallpaper. Replace image, retry.", "桌布解碼失敗，請更換圖片後重試")                                                                   \
    X(SETTINGS_TEST_AGING_SD_MEMORY, "壁纸解码内存不足，稍后重试", "Not enough memory to decode. Retrying.", "桌布解碼記憶體不足，稍後重試")                                                                               \
    X(SETTINGS_TEST_AGING_SD_TASK, "壁纸读取任务创建失败，稍后重试", "Cannot start wallpaper read task. Retrying.", "桌布讀取任務建立失敗，稍後重試")                                                                       \
    X(SETTINGS_TEST_AGING_RESTART_COUNT_FMT, "重启次数：%d", "Restarts: %d", "重新啟動次數：%d")                                                                                                               \
    X(SETTINGS_TEST_AGING_SAVE_FAILED, "老化状态保存失败，正在重试", "Cannot save aging state. Retrying.", "老化狀態儲存失敗，正在重試")                                                                                 \
    X(SETTINGS_TEST_AGING_RUNNING, "老化测试中（震动循环）", "Aging in progress", "老化測試中（震動迴圈）")                                                                                                          \
    X(STANDBY, "待命", "Standby", "待命")                                                                                                                                                          \
    X(CONNECTING, "连接中...", "Connecting...", "連線中...")                                                                                                                                            \
    X(LISTENING, "聆听中...", "Listening...", "聆聽中...")                                                                                                                                              \
    X(SPEAKING, "回答中...", "Speaking...", "回答中...")                                                                                                                                                \
    X(PLEASE_WAIT, "请稍候...", "Please wait...", "請稍候...")                                                                                                                                          \
    X(LOADING_PROTOCOL, "登录服务...", "Logging in...", "登入服務...")                                                                                                                                    \
    X(VOICE_STARTING_NET, "正在联网启动，完成后自动开始", "Connecting; will start automatically", "正在連線啟動，完成後自動開始")                                                                                          \
    X(SERVER_NOT_CONNECTED, "无法连接服务，请稍后再试", "Unable to connect to service", "無法連線服務，請稍後再試")                                                                                                    \
    X(WIFI_CONFIG_MODE, "配网模式", "Wi-Fi Setup", "配網模式")                                                                                                                                         \
    X(NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網")                                                                                                                                 \
    X(VERSION, "版本 ", "Ver ", "版本 ")                                                                                                                                                            \
    X(ERROR, "错误", "Error", "錯誤")                                                                                                                                                              \
    X(CHECKING_NEW_VERSION, "检查新版本...", "Checking for new version...", "檢查新版本...")                                                                                                                \
    X(ACTIVATION, "激活设备", "Activation", "啟用裝置")                                                                                                                                                \
    X(ACTIVATION_CODE_FMT, "验证码:%s", "Code:%s", "驗證碼:%s")                                                                                                                                         \
    X(OTA_UPGRADE, "OTA 升级", "OTA Upgrade", "OTA 升級")                                                                                                                                              \
    X(UPGRADING, "正在升级系统...", "System is upgrading...", "正在升級系統...")                                                                                                                              \
    X(UPGRADE_FAILED, "升级失败", "Upgrade failed", "升級失敗")                                                                                                                                        \
    X(OTA_SUCCESS_REBOOT, "升级成功，即将重启", "Upgrade OK, rebooting", "升級成功，即將重新啟動")                                                                                                                   \
    X(OTA_MANUAL, "手动升级", "Manual upgrade", "手動升級")                                                                                                                                            \
    X(SERVER_ERROR, "服务错误", "Server error", "服務錯誤")                                                                                                                                            \
    X(SERVER_TIMEOUT, "服务超时", "Server timeout", "服務逾時")                                                                                                                                        \
    X(OTA_TITLE, "系统升级", "System upgrade", "系統升級")                                                                                                                                             \
    X(OTA_CUR_VER_FMT, "当前版本: %s", "Current: %s", "目前版本: %s")                                                                                                                                      \
    X(OTA_NEW_VER_FMT, "新版本: %s", "New: %s", "新版本: %s")                                                                                                                                            \
    X(OTA_HINT, "升级过程请勿断电", "Do not power off during upgrade", "升級過程請勿斷電")                                                                                                                     \
    X(OTA_CONFIRM_FMT, "发现新版本 %s\n是否升级？", "New version %s\nUpgrade?", "發現新版本 %s\n是否升級？")                                                                                                            \
    X(OTA_SD_CONFIRM_FMT, "SD 固件升级\n当前 %s\n是否升级？", "SD firmware\nCurrent %s\nUpgrade?", "SD 韌體升級\n目前 %s\n是否升級？")                                                                                         \
    X(OTA_SD_CONFIRM_VER_FMT, "SD 固件升级\n当前 %s，SD %s\n是否升级？", "SD firmware\nCurrent %s, SD %s\nUpgrade?", "SD 韌體升級\n目前 %s，SD %s\n是否升級？")                                                                                         \
    X(OTA_MANUAL_CONFIRM_FMT, "收到网络升级请求\n当前 %s\n是否升级？", "Network upgrade requested\nCurrent %s\nUpgrade?", "收到網路升級請求\n目前 %s\n是否升級？") \
    X(OTA_MANUAL_AUTO_FMT, "收到网络升级请求\n%d 秒后自动升级\n可按取消", "Network upgrade requested\nAuto-upgrade in %d s\nTap Cancel to stop", "收到網路升級請求\n%d 秒後自動升級\n可按取消") \
    X(OTA_CONFIRM_SETTING, "升级前确认", "Confirm before upgrade", "升級前確認") \
    X(OTA_UPGRADE_NOW, "立即升级", "Upgrade now", "立即升級")                                                                                                                                          \
    X(OTA_IGNORE_VERSION, "忽略此版本", "Ignore version", "忽略此版本")                                                                                                                                  \
    X(OTA_REMIND_LATER, "稍后提醒", "Remind later", "稍後提醒")                                                                                                                                        \
    X(COMMON_CANCEL, "取消", "Cancel", "取消")                                                                                                                                                     \
    X(COMMON_REMOVE, "删除", "Delete", "刪除")                                                                                                                                                     \
    X(COMMON_SELECT_ALL, "全选", "Select all", "全選")                                                                                                                                             \
    X(TASK_API_ERROR, "接口返回错误", "API error", "介面返回錯誤")                                                                                                                                         \
    X(TASK_BATCH_COMPLETING, "批量完成中...", "Batch completing...", "批次完成中...")                                                                                                                       \
    X(TASK_BATCH_FAIL, "批量操作失败", "Batch failed", "批次操作失敗")                                                                                                                                     \
    X(TASK_BATCH_REMOVING, "批量删除中...", "Deleting selected items...", "批次刪除中...")                                                                                                                           \
    X(TASK_BATCH_RESULT_FMT, "成功 %d，失败 %d", "%d ok, %d failed", "成功 %d，失敗 %d")                                                                                                                       \
    X(TASK_BATCH_START_FAIL, "批量任务启动失败", "Failed to start batch", "批次任務啟動失敗")                                                                                                                  \
    X(TASK_CHOOSE_ACTION, "选择操作", "Choose action", "選擇操作")                                                                                                                                     \
    X(TASK_COMPLETE, "完成", "Done", "完成")                                                                                                                                                       \
    X(TASK_COMPLETED, "已完成", "Completed", "已完成")                                                                                                                                               \
    X(TASK_COMPLETED_N_FMT, "已完成 %d 项", "Completed %d", "已完成 %d 項")                                                                                                                                \
    X(TASK_COMPLETE_FAIL, "完成失败", "Complete failed", "完成失敗")                                                                                                                                   \
    X(TASK_COMPLETE_START_FAIL, "完成任务启动失败", "Failed to start complete", "完成任務啟動失敗")                                                                                                            \
    X(TASK_COMPLETE_TODO, "完成待办", "Complete", "完成待辦")                                                                                                                                          \
    X(TASK_COMPLETING, "完成中...", "Completing...", "完成中...")                                                                                                                                       \
    X(TASK_CONNECTING_NET, "正在联网…", "Connecting…", "正在連線…")                                                                                                                                     \
    X(TASK_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗")                                                                                                                                 \
    X(TASK_DATA_FORMAT_ERR, "数据格式错误", "Bad data format", "資料格式錯誤")                                                                                                                             \
    X(TASK_DELETED, "已删除", "Deleted", "已刪除")                                                                                                                                                   \
    X(TASK_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗")                                                                                                                                       \
    X(TASK_DELETE_START_FAIL, "删除任务启动失败", "Failed to start delete", "刪除任務啟動失敗")                                                                                                                \
    X(TASK_DELETE_TODO, "删除待办", "Delete", "刪除待辦")                                                                                                                                              \
    X(TASK_DELETING, "删除中...", "Deleting...", "刪除中...")                                                                                                                                           \
    X(TASK_DONE_OK, "任务已完成", "Task completed", "任務已完成")                                                                                                                                        \
    X(TASK_EMPTY_DONE, "暂无已完成任务", "No completed tasks", "尚無已完成任務")                                                                                                                             \
    X(TASK_EMPTY_TODO, "暂无待办", "No todos", "尚無待辦")                                                                                                                                             \
    X(TASK_INVALID, "无效待办", "Invalid todo", "無效待辦")                                                                                                                                            \
    X(TASK_LOAD_FAIL, "加载失败", "Load failed", "載入失敗")                                                                                                                                           \
    X(TASK_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網")                                                                                                                            \
    X(TASK_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒")                                                                                                                               \
    X(TASK_NO_COMPLETABLE, "没有可完成的待办", "Nothing to complete", "沒有可完成的待辦")                                                                                                                      \
    X(TASK_NO_NETWORK, "无网络", "No network", "無網路")                                                                                                                                             \
    X(TASK_PARSE_FAIL, "响应解析失败", "Response parse failed", "回應解析失敗")                                                                                                                            \
    X(TASK_PLEASE_WAIT, "请稍候...", "Please wait...", "請稍候...")                                                                                                                                     \
    X(TASK_REFRESH, "刷新", "Refresh", "重新整理")                                                                                                                                                     \
    X(TASK_REFRESHED, "已刷新", "Refreshed", "已重新整理")                                                                                                                                               \
    X(TASK_REFRESHING, "刷新中...", "Refreshing...", "重新整理中...")                                                                                                                                       \
    X(TASK_REFRESH_START_FAIL, "刷新启动失败", "Failed to start refresh", "啟動重新整理失敗")                                                                                                                  \
    X(TASK_REMOVED_N_FMT, "已删除 %d 项", "Deleted %d", "已刪除 %d 項")                                                                                                                                    \
    X(TASK_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗")                                                                                                                                     \
    X(TASK_SERVICE_NOT_CONFIGURED, "未配置清单服务", "Checklist service not configured", "尚未設定清單服務")                                                                                                                     \
    X(TASK_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d")                                                                                                                                         \
    X(TASK_SELECT_FIRST, "请先选择", "Select items first", "請先選擇")                                                                                                                                 \
    X(TASK_TAB_DONE, "已完成", "Done", "已完成")                                                                                                                                                     \
    X(TASK_TAB_TODO, "待办", "Todo", "待辦")                                                                                                                                                       \
    X(TASK_TITLE_DONE, "已完成", "Done", "已完成")                                                                                                                                                   \
    X(TASK_TITLE_TODO, "待办事项", "Schedule", "待辦事項")                                                                                                                                             \
    X(CONNECTED_TO, "已连接 ", "Connected ", "已連線 ")                                                                                                                                               \
    X(SETTINGS_NET_WIFI_CFG_HINT, "扫描附近 WiFi，选择后输入密码", "Scan nearby Wi-Fi and enter the password", "掃描附近 WiFi，選擇後輸入密碼")                                                                             \
    X(SETTINGS_NET_REBOOT_COUNT_FMT, "%s\n%d 秒后重启…", "%s\nRebooting in %d s…", "%s\n%d 秒後重新啟動…")                                                                                                         \
    X(SETTINGS_NET_REBOOTING, "正在重启…", "Rebooting…", "正在重新啟動…")                                                                                                                                   \
    X(NETWORK_TITLE, "配置 WIFI", "Configure Wi-Fi", "設定 WIFI")                                                                                                                                       \
    X(NETWORK_TAB_NEARBY, "附近", "Nearby", "附近")                                                                                                                                                \
    X(NETWORK_TAB_SAVED, "已保存", "Saved", "已儲存")                                                                                                                                                \
    X(NETWORK_SCAN, "刷新", "Refresh", "重新整理")                                                                                                                                                     \
    X(NETWORK_SCANNING, "正在扫描附近 WiFi…", "Scanning nearby Wi-Fi…", "正在掃描附近 WiFi…")                                                                                                                    \
    X(NETWORK_WIFI_INIT, "正在初始化 WiFi…", "Initializing Wi-Fi…", "正在初始化 WiFi…")                                                                                                                        \
    X(NETWORK_WIFI_INIT_FAIL, "WiFi 初始化失败", "Wi-Fi init failed", "WiFi 初始化失敗")                                                                                                                      \
    X(NETWORK_SCAN_FAIL, "启动扫描失败", "Failed to start scan", "啟動掃描失敗")                                                                                                                           \
    X(NETWORK_SCAN_TIMEOUT, "扫描超时", "Scan timed out", "掃描逾時")                                                                                                                                  \
    X(NETWORK_SCAN_DONE_FMT, "扫描完成，共 %d 个网络", "Scan done, %d networks", "掃描完成，共 %d 個網路")                                                                                                           \
    X(NETWORK_SCAN_TASK_FAIL, "无法启动扫描任务", "Cannot start scan task", "無法啟動掃描任務")                                                                                                                \
    X(NETWORK_NEARBY_EMPTY, "未发现网络，点「刷新」重试", "No networks. Tap Refresh to retry", "未發現網路，點「重新整理」重試")                                                                                             \
    X(NETWORK_SAVED_EMPTY, "暂无已保存的 WiFi", "No saved Wi-Fi yet", "尚無已儲存的 WiFi")                                                                                                                      \
    X(NETWORK_AUTH_OPEN, "[开放]", "[Open]", "[開放]")                                                                                                                                               \
    X(NETWORK_AUTH_SECURE, "[加密]", "[Secured]", "[加密]")                                                                                                                                          \
    X(NETWORK_CONNECT_TO_FMT, "连接到：%s", "Connect to: %s", "連線到：%s")                                                                                                                              \
    X(NETWORK_PWD_HINT, "请输入 WiFi 密码（8~63 字符）", "Enter Wi-Fi password (8–63 chars)", "請輸入 WiFi 密碼（8~63 字元）")                                                                                              \
    X(NETWORK_CANCEL, "取消", "Cancel", "取消")                                                                                                                                                    \
    X(NETWORK_CONNECTING_FMT, "正在连接 %s …", "Connecting to %s …", "正在連線 %s …")                                                                                                                       \
    X(NETWORK_CONNECTED_FMT, "已连接 %s", "Connected to %s", "已連線 %s")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL, "连接失败", "Connection failed", "連線失敗")                                                                                                                               \
    X(NETWORK_CONNECT_FAIL_REFRESH, "请重新刷新 WiFi 列表", "Please refresh the Wi-Fi list", "請重新重新整理 WiFi 清單")                                                                                               \
    X(NETWORK_CONNECT_TIMEOUT, "连接超时", "Connection timed out", "連線逾時")                                                                                                                         \
    X(NETWORK_CONNECT_TIMEOUT_HINT, "未能在 15 秒内完成连接，请重试", "Could not connect within 15s; retry", "未能在 15 秒內完成連線，請重試")                                                                               \
    X(NETWORK_CONNECT_TASK_FAIL, "无法启动连接任务", "Cannot start connect task", "無法啟動連線任務")                                                                                                          \
    X(NETWORK_SSID_INVALID, "SSID 不合法", "Invalid SSID", "SSID 不合法")                                                                                                                                 \
    X(NETWORK_PWD_TOO_LONG, "密码超长", "Password too long", "密碼超長")                                                                                                                               \
    X(NETWORK_ERR_BAD_PASSWORD, "密码错误，请重新输入", "Wrong password; try again", "密碼錯誤，請重新輸入")                                                                                                       \
    X(NETWORK_ERR_AP_GONE, "未找到该 WiFi（信号丢失）", "Wi-Fi not found (signal lost)", "未找到該 WiFi（訊號丟失）")                                                                                                   \
    X(NETWORK_ERR_ASSOC, "关联失败，路由器拒绝连接", "Association failed; AP rejected", "關聯失敗，路由器拒絕連線")                                                                                                    \
    X(NETWORK_ERR_WEAK, "信号太弱，连接超时", "Signal too weak; timed out", "訊號太弱，連線逾時")                                                                                                                \
    X(NETWORK_ERR_REASON_FMT, "连接被拒绝 (reason=%u)", "Rejected (reason=%u)", "連線被拒絕 (reason=%u)")                                                                                                            \
    X(NETWORK_DEFAULT_FMT, "%s（默认）", "%s (default)", "%s（預設）")                                                                                                                                   \
    X(NETWORK_SET_DEFAULT, "置顶", "Default", "置頂")                                                                                                                                              \
    X(NETWORK_DELETE, "删除", "Delete", "刪除")                                                                                                                                                    \
    X(NETWORK_CLEAR_ALL, "清空", "Clear", "清空")                                                                                                                                                  \
    X(NETWORK_SET_DEFAULT_OK, "已设为默认网络", "Set as default network", "已設為預設網路")                                                                                                                  \
    X(NETWORK_DELETED_OK, "已删除该网络", "Network deleted", "已刪除該網路")                                                                                                                               \
    X(NETWORK_CLEARED_OK, "已清空已保存网络", "Cleared saved networks", "已清空已儲存網路")                                                                                                                    \
    X(WIFI_STATUS_SCANNING, "WiFi扫描中", "WiFi scanning", "WiFi掃描中")                                                                                                                                 \
    X(WIFI_STATUS_CONNECTING, "WiFi连接中", "WiFi connecting", "WiFi連線中")                                                                                                                             \
    X(VOLUME, "音量 ", "Volume ", "音量 ")                                                                                                                                                          \
    X(BOOK_ANTIALIAS, "抗锯齿", "Anti-aliasing", "抗鋸齒")                                                                                                                                           \
    X(BOOK_BAD_ARG, "参数错误", "Invalid argument", "參數錯誤")                                                                                                                                        \
    X(BOOK_BLANK, "（空白）", "(Blank)", "（空白）")                                                                                                                                                   \
    X(BOOK_BODY, "正文", "Body", "正文")                                                                                                                                                           \
    X(BOOK_CANCELLED, "已取消", "Cancelled", "已取消")                                                                                                                                               \
    X(BOOK_CHAPTER_FMT, "第%d章", "Ch.%d", "第%d章")                                                                                                                                                 \
    X(BOOK_CHAPTER_NO_TEXT, "（本章无文本）", "(No text in chapter)", "（本章無文字）")                                                                                                                      \
    X(BOOK_CHAPTER_PROGRESS, "底栏信息", "Footer info", "底欄資訊")                                                                                                                                    \
    X(BOOK_CHECKSUM_FAIL, "校验失败", "Checksum failed", "驗證失敗")                                                                                                                                   \
    X(BOOK_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗")                                                                                                                                 \
    X(BOOK_CONTINUE, "继续阅读", "Continue", "繼續閱讀")                                                                                                                                               \
    X(BOOK_COUNT_FMT, "%d本", "%d", "%d本")                                                                                                                                                        \
    X(BOOK_DELETE_FAILED, "删除失败", "Delete failed", "刪除失敗")                                                                                                                                     \
    X(BOOK_DETAIL, "详情", "Details", "詳情")                                                                                                                                                      \
    X(BOOK_DOWNLOAD_FAIL, "下载失败", "Download failed", "下載失敗")                                                                                                                                   \
    X(BOOK_EMPTY_FILE, "空文件", "Empty file", "空檔案")                                                                                                                                             \
    X(BOOK_FINISHED, "已看完", "Finished", "已看完")                                                                                                                                                 \
    X(BOOK_FONT_EMPTY, "无可用字体", "No fonts", "無可用字型")                                                                                                                                           \
    X(BOOK_FONT_NAME_INVALID, "文件名无效", "Invalid filename", "檔名無效")                                                                                                                            \
    X(BOOK_FONT_TITLE, "字体", "Font", "字型")                                                                                                                                                     \
    X(BOOK_FOOTER_BATTERY, "电量", "Battery", "電量")                                                                                                                                              \
    X(BOOK_FOOTER_PROGRESS, "进度", "Progress", "進度")                                                                                                                                            \
    X(BOOK_FOOTER_TIME, "时间", "Time", "時間")                                                                                                                                                    \
    X(BOOK_FOOTER_TITLE, "章节名", "Chapter", "章節名")                                                                                                                                              \
    X(BOOK_LINE_GAP, "行距", "Line spacing", "行距")                                                                                                                                               \
    X(BOOK_MARGIN_TOP, "上", "Top", "上")                                                                                                                                                        \
    X(BOOK_MARGIN_BOTTOM, "下", "Bottom", "下")                                                                                                                                                  \
    X(BOOK_MARGIN_LEFT, "左", "Left", "左")                                                                                                                                                      \
    X(BOOK_MARGIN_RIGHT, "右", "Right", "右")                                                                                                                                                    \
    X(BOOK_MARGIN, "边距", "Margin", "邊距")                                                                                                                                                       \
    X(BOOK_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒")                                                                                                                               \
    X(BOOK_NO_CONTINUE, "暂无可续", "Nothing to continue", "尚無可續")                                                                                                                                 \
    X(BOOK_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL", "缺少下載位址")                                                                                                                        \
    X(BOOK_NO_LOCAL_FILE, "无本地文件", "No local file", "無本地檔案")                                                                                                                                   \
    X(BOOK_NO_NETWORK, "无网络", "No network", "無網路")                                                                                                                                             \
    X(BOOK_NO_RECENT, "暂无最近阅读", "No recent books", "尚無最近閱讀")                                                                                                                                   \
    X(BOOK_NO_SD, "未检测到 SD 卡\n请插入后重试", "No SD card\nInsert and retry", "未偵測到 SD 卡\n請插入後重試")                                                                                                          \
    X(BOOK_NO_SD_SHORT, "未检测到 SD 卡", "No SD card", "未偵測到 SD 卡")                                                                                                                                    \
    X(BOOK_OPEN_FAILED, "打开失败", "Open failed", "開啟失敗")                                                                                                                                         \
    X(BOOK_OPEN_FAILED_IO, "打开失败\n文件不存在或 SD 读取失败", "Open failed\nFile missing or SD read failed", "開啟失敗\n檔案不存在或 SD 讀取失敗")                                                                            \
    X(BOOK_OPEN_FAILED_DATA, "打开失败\n书籍损坏或正文格式无效", "Open failed\nDamaged book or invalid content", "開啟失敗\n書籍損壞或正文格式無效")                                                                           \
    X(BOOK_OPEN_FAILED_MEMORY, "打开失败\n可用内存不足", "Open failed\nNot enough memory", "開啟失敗\n可用記憶體不足")                                                                                                 \
    X(BOOK_OPEN_FAILED_CACHE, "打开失败\n无法创建或读取阅读缓存，请检查存储卡和剩余空间",                                                                                                  \
      "Open failed\nCannot create or read the cache. Check the SD card and free space", "開啟失敗\n無法建立或讀取閱讀快取，請檢查儲存卡和剩餘空間")                                                                                                    \
    X(BOOK_OPEN_FAILED_UNSUPPORTED, "打开失败\n暂不支持此书籍格式或文件参数",                                                                                                              \
      "Open failed\nUnsupported book format or file parameters", "開啟失敗\n暫不支援此書籍格式或檔案參數")                                                                                                                           \
    X(BOOK_OPEN_CANCELLED, "已取消打开", "Opening cancelled", "已取消開啟")                                                                                                                              \
    X(BOOK_OPEN_FAILED_TASK, "打开失败\n无法启动解析任务", "Open failed\nCannot start parse task", "開啟失敗\n無法啟動解析任務")                                                                                         \
    X(BOOK_OPENING, "正在打开", "Opening", "正在開啟")                                                                                                                                                 \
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
    X(BOOK_FOLDER, "文件夹", "Folder", "資料夾")                                                                                                                                                     \
    X(BOOK_LOADING, "加载中...", "Loading...", "載入中...")                                                                                                                                             \
    X(BOOK_ORIENT_LAND_LEFT, "左横", "Left", "左橫")                                                                                                                                               \
    X(BOOK_ORIENT_LAND_RIGHT, "右横", "Right", "右橫")                                                                                                                                             \
    X(BOOK_ORIENT_PORTRAIT, "竖屏", "Port.", "直向")                                                                                                                                               \
    X(BOOK_OUT_OF_MEMORY, "内存不足", "Out of memory", "記憶體不足")                                                                                                                                     \
    X(BOOK_PAGE_LOAD_FAILED, "无法加载页面", "Cannot load page", "無法載入頁面")                                                                                                                           \
    X(BOOK_PATH_INVALID, "路径无效", "Invalid path", "路徑無效")                                                                                                                                       \
    X(BOOK_READ_DURATION, "阅读时长", "Total time", "閱讀時長")                                                                                                                                        \
    X(BOOK_READ_FAIL, "读取失败", "Read failed", "讀取失敗")                                                                                                                                           \
    X(BOOK_READ_PCT_FMT, "已阅读%d.%d%%", "Read %d.%d%%", "已閱讀%d.%d%%")                                                                                                                                  \
    X(BOOK_RECENT, "最近阅读", "Recent", "最近閱讀")                                                                                                                                                   \
    X(BOOK_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d")                                                                                                                                         \
    X(BOOK_DELETING, "正在删除，请等待操作结束...", "Deleting. Please wait for the operation to finish...", "正在刪除，請等待操作結束...")                                                                                \
    X(BOOK_DELETE_STOPPING, "正在停止，请等待当前文件清理完成...",                                                                                                                         \
      "Stopping. Please wait for the current file cleanup to finish...", "正在停止，請等待目前檔案清理完成...")                                                                                                                   \
    X(BOOK_SHELF_TITLE, "我的书架", "My bookshelf", "我的書架")                                                                                                                                        \
    X(BOOK_SEARCH_HINT, "搜索全部书籍", "Search all books", "搜尋全部書籍") \
    X(PINYIN_DICT_UNAVAILABLE, "中文词表不可用，请检查词表", "Chinese dictionary unavailable. Check dictionary.", "中文詞表不可用，請檢查詞表") \
    X(PINYIN_MODE_KEY, "中", "CN", "中") \
    X(IME_MODE_ZHUYIN, "注音", "ZY", "注音") \
    X(IME_MODE_PINYIN, "拼音", "PY", "拼音") \
    X(IME_CLEAR_KEY, "清除", "Clear", "清除") \
    X(ZHUYIN_TOO_LONG, "注音过长，请先选择候选词", "Too many syllables. Select a candidate first.", "注音過長，請先選擇候選詞") \
    X(PINYIN_INPUT_FULL, "关键词已达长度上限，请删除部分文字", "Keyword is too long. Delete some text.", "關鍵詞已達長度上限，請刪除部分文字") \
    X(PINYIN_TOO_LONG, "连续字母过长，请先选择候选词", "Too many letters. Select a candidate first.", "連續字母過長，請先選擇候選詞") \
    X(BOOK_SEARCH_EMPTY, "未找到匹配的书籍", "No matching books.", "未找到匹配的書籍") \
    X(BOOK_FOLDER_EMPTY, "文件夹为空", "Folder is empty", "資料夾為空") \
    X(BOOK_START, "开始阅读", "Start reading", "開始閱讀")                                                                                                                                             \
    X(BOOK_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable", "儲存目錄不可用")                                                                                                                       \
    X(BOOK_TAP_ZONE_BACK, "返回", "Back", "返回")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_FULL_REFRESH, "全刷一次", "Full refresh", "全螢幕更新一次")                                                                                                                              \
    X(BOOK_TAP_ZONE_MENU, "菜单", "Menu", "選單")                                                                                                                                                  \
    X(BOOK_TAP_ZONE_NEXT, "下一页", "Next", "下一頁")                                                                                                                                                \
    X(BOOK_TAP_ZONE_NONE, "无", "None", "無")                                                                                                                                                    \
    X(BOOK_TAP_ZONE_PREV, "上一页", "Prev", "上一頁")                                                                                                                                                \
    X(BOOK_TAP_ZONES_PICK, "选择动作", "Choose action", "選擇動作")                                                                                                                                    \
    X(BOOK_TAP_ZONES_RESET, "恢复默认", "Reset", "還原預設")                                                                                                                                           \
    X(BOOK_TAP_ZONES_TITLE, "触摸分区", "Tap zones", "觸控分割槽")                                                                                                                                       \
    X(BOOK_TOC, "目录", "Contents", "目錄")                                                                                                                                                        \
    X(BOOK_TOC_BUILDING, "目录识别中…", "Finding contents...", "目錄識別中…")                                                                                                                             \
    X(BOOK_TOC_HOME, "首页", "Home", "首頁")                                                                                                                                                       \
    X(BOOK_TOC_EMPTY, "暂无目录", "No contents", "尚無目錄")                                                                                                                                           \
    X(BOOK_TOC_PAGE_FMT, "目录 %d/%d", "Contents %d/%d", "目錄 %d/%d")                                                                                                                                   \
    X(BOOK_TODAY_DURATION, "今日时长", "Today", "今日時長")                                                                                                                                            \
    X(BOOK_UNDERLINE, "下划线", "Underline", "下畫線")                                                                                                                                               \
    X(BOOK_UNDERLINE_DASHED, "虚线", "Dashed", "虛線")                                                                                                                                             \
    X(BOOK_UNDERLINE_SOLID, "实线", "Solid", "實線")                                                                                                                                               \
    X(BOOK_WRITE_FAIL, "写文件失败", "Write failed", "寫檔案失敗")                                                                                                                                       \
    X(CLOUD_API_ERROR, "接口返回错误", "API error", "介面返回錯誤")                                                                                                                                        \
    X(CLOUD_CANCELLED, "已取消", "Cancelled", "已取消")                                                                                                                                              \
    X(CLOUD_CANCELLING, "正在取消…", "Cancelling…", "正在取消…")                                                                                                                                        \
    X(CLOUD_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗")                                                                                                                                \
    X(CLOUD_CONNECT_NET, "连接网络…", "Connecting…", "連線網路…")                                                                                                                                       \
    X(CLOUD_CONNECTING_NET, "正在联网…", "Connecting…", "正在連線…")                                                                                                                                    \
    X(CLOUD_COVER_FAIL, "封面加载失败", "Cover load failed", "封面載入失敗")                                                                                                                               \
    X(CLOUD_DATA_FORMAT_ERR, "数据格式错误", "Bad data format", "資料格式錯誤")                                                                                                                            \
    X(CLOUD_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗")                                                                                                                                      \
    X(CLOUD_DOWNLOADED, "已下载", "Downloaded", "已下載") \
    X(CLOUD_DOWNLOAD_FAIL, "下载失败", "Download failed", "下載失敗")                                                                                                                                  \
    X(CLOUD_EMPTY_ALL, "暂无文件", "No files", "尚無檔案")                                                                                                                            \
    X(CLOUD_EMPTY_BOOK, "暂无书籍", "No books", "尚無書籍")                                                                                                                                            \
    X(CLOUD_EMPTY_FONT, "暂无字体", "No fonts", "尚無字型")                                                                                                                                            \
    X(CLOUD_EMPTY_WALLPAPER, "暂无壁纸", "No Walls", "尚無桌布")                                                                                                                                       \
    X(CLOUD_FETCHING_LIST, "正在拉取列表…", "Fetching list…", "正在拉取清單…")                                                                                                                              \
    X(CLOUD_JSON_CREATE_FAIL, "JSON 创建失败", "JSON create failed", "JSON 建立失敗")                                                                                                                       \
    X(CLOUD_JSON_PARSE_FAIL, "JSON 解析失败", "JSON parse failed", "JSON 解析失敗")                                                                                                                         \
    X(CLOUD_JSON_SERIALIZE_FAIL, "JSON 序列化失败", "JSON serialize failed", "JSON 序列化失敗")                                                                                                               \
    X(CLOUD_LOAD_COVER, "加载封面…", "Loading covers…", "載入封面…")                                                                                                                                    \
    X(CLOUD_LOADING, "加载中…", "Loading…", "載入中…")                                                                                                                                                \
    X(CLOUD_LOCAL_REMOVED_N_FMT, "已删除 %d 个本地文件", "Deleted %d local files", "已刪除 %d 個本機檔案") \
    X(CLOUD_MISSING_TASK_ID, "缺少 taskId", "Missing taskId", "缺少 taskId")                                                                                                                              \
    X(CLOUD_NEED_WIFI_CFG, "请先完成配网", "Set up Wi-Fi first", "請先完成配網")                                                                                                                           \
    X(CLOUD_NET_NOT_READY, "网络未就绪", "Network not ready", "網路未就緒")                                                                                                                              \
    X(CLOUD_NO_COVER, "暂无封面", "No cover", "尚無封面")                                                                                                                                              \
    X(CLOUD_NO_DOWNLOAD_URL, "缺少下载地址", "Missing download URL", "缺少下載位址")                                                                                                                       \
    X(CLOUD_NO_LOCAL_FILE, "无本地文件", "No local file", "無本地檔案")                                                                                                                                  \
    X(CLOUD_NO_NETWORK, "无网络", "No network", "無網路")                                                                                                                                            \
    X(CLOUD_NO_SD, "未检测到 SD 卡", "No SD card", "未偵測到 SD 卡")                                                                                                                                         \
    X(CLOUD_NOT_DOWNLOADED, "尚未下载", "Not downloaded yet", "尚未下載") \
    X(CLOUD_PATH_INVALID, "路径无效", "Invalid path", "路徑無效")                                                                                                                                      \
    X(CLOUD_PENDING, "Google Drive", "Google Drive", "Google Drive")                                                                                                                                                 \
    X(CLOUD_PLEASE_WAIT, "请稍候", "Please wait", "請稍候")                                                                                                                                          \
    X(CLOUD_PREVIEW_FAIL, "无法预览", "Cannot preview", "無法預覽")                                                                                                                                    \
    X(CLOUD_PREVIEW_START_FAIL, "预览启动失败", "Failed to start preview", "預覽啟動失敗")                                                                                                                 \
    X(CLOUD_REFRESH, "刷新", "Refresh", "重新整理")                                                                                                                                                    \
    X(CLOUD_REFRESHED, "已刷新", "Refreshed", "已重新整理")                                                                                                                                              \
    X(CLOUD_REFRESHING, "刷新中…", "Refreshing…", "重新整理中…")                                                                                                                                          \
    X(CLOUD_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗")                                                                                                                                    \
    X(CLOUD_FETCH_FAIL, "获取列表失败，请检查网络后重试",                                                                                                                              \
      "Failed to fetch the list. Check your network and try again.", "取得清單失敗，請檢查網路後重試")                                                                                                               \
    X(CLOUD_SAVE, "保存", "Save", "儲存")                                                                                                                                                          \
    X(CLOUD_FILE_EXISTS, "此位置已有同名文件", "A file with this name already exists", "此位置已有同名檔案")                                                                                                     \
    X(CLOUD_CONFLICT_FMT, "此位置已有同名文件\n%s\n请选择保存方式", "File already exists\n%s\nChoose how to save", "此位置已有同名檔案\n%s\n請選擇儲存方式")                                                                         \
    X(CLOUD_KEEP_BOTH, "保留两份", "Keep both", "保留兩份")                                                                                                                                            \
    X(CLOUD_SKIP_FILE, "跳过此文件", "Skip file", "略過此檔案")                                                                                                                                          \
    X(CLOUD_REPLACE_FILE, "覆盖原文件", "Replace file", "覆蓋原檔案")                                                                                                                                    \
    X(CLOUD_SAVE_FAIL, "保存失败", "Save failed", "儲存失敗")                                                                                                                                          \
    X(CLOUD_SAVE_LOCAL, "保存到本地", "Save to device", "儲存到本地")                                                                                                                                    \
    X(CLOUD_SAVED_0_1, "已保存 0 / 共 1", "Saved 0 / 1", "已儲存 0 / 共 1")                                                                                                                                   \
    X(CLOUD_SAVED_FMT, "已保存 %d / 共 %d", "Saved %d / %d", "已儲存 %d / 共 %d")                                                                                                                               \
    X(CLOUD_SAVED_SYNC_FAIL, "已保存(同步失败)", "Saved (sync failed)", "已儲存(同步失敗)")                                                                                                                    \
    X(CLOUD_SAVING, "正在保存", "Saving", "正在儲存")                                                                                                                                                  \
    X(CLOUD_SAVING_NAME_FMT, "正在保存\n%s", "Saving\n%s", "正在儲存\n%s")                                                                                                                                 \
    X(CLOUD_SELECT_FIRST, "请先选择", "Select items first", "請先選擇")                                                                                                                                \
    X(CLOUD_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d")                                                                                                                                        \
    X(CLOUD_SERVICE_NOT_CONFIGURED, "尚未配置服务器地址", "Server address not configured", "尚未設定伺服器位址") \
    X(CLOUD_STORAGE_UNAVAIL, "存储目录不可用", "Storage unavailable", "儲存目錄不可用")                                                                                                                      \
    X(CLOUD_SYNC_FAIL, "同步失败", "Sync failed", "同步失敗")                                                                                                                                          \
    X(CLOUD_TAB_ALL, "全部", "All", "全部")                                                                                                                                                        \
    X(CLOUD_TAB_APP, "Drive", "Drive", "Drive")                                                                                                                                                \
    X(CLOUD_TAB_AP, "AP传输", "Hotspot", "AP傳輸")                                                                                                                                                   \
    X(CLOUD_TAB_USB, "USB传输", "USB", "USB傳輸")                                                                                                                                                     \
    X(CLOUD_AP_STEP1, "第一步", "Step 1", "第一步")                                                                                                                                                  \
    X(CLOUD_AP_JOIN, "连接设备热点，或扫码连接", "Join the hotspot, or scan to join", "連線裝置熱點，或掃描 QR Code 連線")                                                                                                      \
    X(CLOUD_AP_SSID_FMT, "WiFi名称：%s", "Wi-Fi: %s", "WiFi名稱：%s")                                                                                                                                      \
    X(CLOUD_AP_STEP2, "第二步", "Step 2", "第二步")                                                                                                                                                  \
    X(CLOUD_AP_OPEN, "用浏览器打开以下地址：", "Open this address in a browser:", "用瀏覽器開啟以下位址：")                                                                                                          \
    X(CLOUD_AP_HINT, "或扫码打开地址", "Or scan to open it", "或掃描 QR Code 開啟位址")                                                                                                                               \
    X(CLOUD_AP_OPENING, "AP打开中...", "Starting hotspot...", "AP開啟中...")                                                                                                                              \
    X(CLOUD_AP_FAIL, "热点启动失败", "Hotspot failed to start", "熱點啟動失敗")                                                                                                                            \
    X(CLOUD_AP_FAIL_INIT, "WiFi初始化失败", "Wi-Fi init failed", "WiFi初始化失敗")                                                                                                                           \
    X(CLOUD_AP_FAIL_START, "热点打开失败", "Hotspot failed to start", "熱點開啟失敗")                                                                                                                      \
    X(CLOUD_AP_FAIL_HTTP, "网页服务启动失败", "Web page failed to start", "網頁服務啟動失敗")                                                                                                                  \
    X(CLOUD_WIFI_FAIL, "WiFi连接失败", "Wi-Fi connection failed", "WiFi連線失敗")                                                                                                                          \
    X(CLOUD_CELLULAR_NEED_WIFI, "当前为4G联网，请切换到Wi-Fi后重试", "Using 4G. Switch to Wi-Fi and try again.", "目前為4G 連線，請切換到Wi-Fi後重試")                                                                           \
    X(CLOUD_USB_WAY, "方式一", "Method", "方式一")                                                                                                                                                   \
    X(CLOUD_TAB_BOOK, "书籍", "Books", "書籍")                                                                                                                                                     \
    X(CLOUD_TAB_FONT, "字体", "Fonts", "字型")                                                                                                                                                     \
    X(CLOUD_TAB_WALLPAPER, "壁纸", "Walls", "桌布")                                                                                                                                                \
    X(CLOUD_TASK_FAIL, "任务失败", "Task failed", "任務失敗")                                                                                                                                          \
    X(CLOUD_TYPE_BOOK, "书籍", "Book", "書籍")                                                                                                                                                     \
    X(CLOUD_TYPE_FONT, "字体", "Font", "字型")                                                                                                                                                     \
    X(CLOUD_TYPE_WALLPAPER, "壁纸", "Walls", "桌布")                                                                                                                                               \
    X(CLOUD_UNKNOWN_TYPE, "未知类型", "Unknown type", "未知型別")                                                                                                                                      \
    X(CLOUD_WAIT_DOWNLOAD, "请等待下载任务结束", "Wait for download to finish", "請等待下載任務結束")                                                                                                            \
    X(COMMON_DELETE, "删除", "Delete", "刪除")                                                                                                                                                     \
    X(COMMON_DELETE_CONFIRM, "确认删除所选内容？", "Delete the selected content?", "確認刪除所選內容？") \
    X(COMMON_OFF, "关闭", "Off", "關閉")                                                                                                                                                           \
    X(COMMON_ON, "开启", "On", "開啟")                                                                                                                                                             \
    X(STANDBY_CONN_FAIL, "创建连接失败", "Connection failed", "建立連線失敗")                                                                                                                              \
    X(STANDBY_DATE_FMT, "%02d月%02d日", "%02d/%02d", "%02d月%02d日")                                                                                                                                       \
    X(STANDBY_DATE_PLACEHOLDER, "--月--日", "--/--", "--月--日")                                                                                                                                       \
    X(STANDBY_DECODE_FAIL, "解码失败", "Decode failed", "解碼失敗")                                                                                                                                    \
    X(STANDBY_EMPTY_TODO, "暂无待办", "No todos", "尚無待辦")                                                                                                                                          \
    X(STANDBY_NO_DATA, "无数据", "No data", "無資料")                                                                                                                                                \
    X(STANDBY_NO_NETWORK, "无网络", "No network", "無網路")                                                                                                                                          \
    X(STANDBY_NO_TODO_CACHE, "暂无清单缓存", "No task cache", "尚無清單快取")                                                                                                                              \
    X(STANDBY_NO_WEATHER, "无天气", "No weather", "無天氣")                                                                                                                                          \
    X(STANDBY_PARSE_FAIL, "解析失败", "Parse failed", "解析失敗")                                                                                                                                      \
    X(STANDBY_REQUEST_FAIL, "请求失败", "Request failed", "請求失敗")                                                                                                                                  \
    X(STANDBY_WEATHER_FAIL, "天气失败", "Weather failed", "天氣失敗")                                                                                                                                  \
    X(STANDBY_WP_NOT_FOUND, "未找到待机壁纸", "Standby wallpaper not found", "未找到待機桌布")                                                                                                               \
    X(WALLPAPER_ADJUST, "调整", "Adjust", "調整")                                                                                                                                                  \
    X(WALLPAPER_CHIP_SHUTDOWN, "关机", "Power-off", "關機")                                                                                                                                        \
    X(WALLPAPER_CHIP_STANDBY, "待机", "Standby", "待機")                                                                                                                                           \
    X(WALLPAPER_DELETE_BTN, "删除壁纸", "Delete wallpaper", "刪除桌布")                                                                                                                                \
    X(WALLPAPER_DELETE_FAIL, "删除失败", "Delete failed", "刪除失敗")                                                                                                                                  \
    X(WALLPAPER_DELETE_START_FAIL, "删除启动失败", "Failed to start delete", "刪除啟動失敗")                                                                                                               \
    X(WALLPAPER_DELETING, "正在删除…", "Deleting…", "正在刪除…")                                                                                                                                        \
    X(WALLPAPER_EMPTY_FMT, "暂无壁纸\n请放到 %s", "No wallpapers\nPlace in %s", "尚無桌布\n請放到 %s")                                                                                                            \
    X(WALLPAPER_ENABLE_FAIL, "启用失败", "Enable failed", "啟用失敗")                                                                                                                                  \
    X(WALLPAPER_FILE_MISSING, "文件不存在", "File not found", "檔案不存在")                                                                                                                              \
    X(WALLPAPER_LOADING, "加载中…", "Loading…", "載入中…")                                                                                                                                            \
    X(WALLPAPER_ENTER_LOADING, "壁纸正在加载中...", "Loading wallpaper...", "桌布正在載入中...")                                                                                                                \
    X(WALLPAPER_MIRROR_H, "镜像", "Mirror", "映象")                                                                                                                                                \
    X(WALLPAPER_NAME_INVALID, "文件名无效", "Invalid filename", "檔名無效")                                                                                                                            \
    X(WALLPAPER_OVERWRITE, "覆盖", "Overwrite", "覆蓋")                                                                                                                                            \
    X(WALLPAPER_PATH_INVALID, "路径无效", "Invalid path", "路徑無效")                                                                                                                                  \
    X(WALLPAPER_ROTATE_LEFT, "左转", "Left", "左轉")                                                                                                                                               \
    X(WALLPAPER_ROTATE_RIGHT, "右转", "Right", "右轉")                                                                                                                                             \
    X(WALLPAPER_SAVE, "保存", "Save", "儲存")                                                                                                                                                      \
    X(WALLPAPER_SAVE_AS, "另存为", "Save as", "另存新檔")                                                                                                                                              \
    X(WALLPAPER_SAVE_FAIL, "保存失败", "Save failed", "儲存失敗")                                                                                                                                      \
    X(WALLPAPER_SAVING, "正在保存…", "Saving…", "正在儲存…")                                                                                                                                            \
    X(WALLPAPER_SELECTED_FMT, "已选 %d", "Selected %d", "已選 %d")                                                                                                                                    \
    X(WALLPAPER_SET_SHUTDOWN, "设为关机", "Set as power-off", "設為關機")                                                                                                                              \
    X(WALLPAPER_SET_STANDBY, "设为待机", "Set as standby", "設為待機")                                                                                                                                 \
    X(WALLPAPER_SET_READING, "设为阅读背景", "Set as reading background", "設為閱讀背景")                                                                                                                  \
    X(WALLPAPER_READING_ON, "已设为阅读背景", "Reading background selected", "已設為閱讀背景")                                                                                                               \
    X(WALLPAPER_DISPLAY_MODE, "显示方式", "Display mode", "顯示方式")                                                                                                                                  \
    X(WALLPAPER_DECODE_FAIL_CODE, "解码失败（%u）", "Decode failed (%u)", "解碼失敗（%u）")                                                                                                                  \
    X(WALLPAPER_MODE_FULLSCREEN, "全屏壁纸", "Fullscreen wallpaper", "全螢幕桌布")                                                                                                                       \
    X(WALLPAPER_MODE_OVERLAY, "透明壁纸", "Transparent wallpaper", "透明桌布")                                                                                                                         \
    X(WALLPAPER_CLEAR_SELECTION, "取消设置", "Clear selection", "取消設定")                                                                                                                            \
    X(WALLPAPER_SHUTDOWN_ON, "已设为关机", "Power-off selected", "已設為關機")                                                                                                                           \
    X(WALLPAPER_STANDBY_ON, "已设为待机", "Standby selected", "已設為待機") \
    X(SETTINGS_DEVICE_INFORMATION, "设备信息", "Device information", "裝置資訊") \
    X(SETTINGS_CONVERSATION_SPEECH_SETTINGS, "语音设置", "Speech settings", "語音設定") \
    X(SETTINGS_CONVERSATION_CLOUD_SERVICE, "云服务", "Cloud service", "雲端服務") \
    X(SETTINGS_CONVERSATION_BAIWEN_AI, "百问AI", "Baiwen AI", "百問AI") \
    X(SETTINGS_CONVERSATION_XIAOZHI_AI, "小智AI", "Xiaozhi AI", "小智AI") \
    X(SETTINGS_CONVERSATION_NETEASE_AI, "网易AI", "NetEase AI", "網易AI") \
    X(SETTINGS_FONT_DEFAULT_FONT, "默认字体", "Default font", "預設字型") \
    X(SETTINGS_FONT_THE_WORLD_IS_FULL_OF_STORIES_MAKE_TIME_FOR_A_LITTLE_READING_01234, "山川湖海，万物有声。\n阅读，让每一刻更从容。\n0123456789  ABCDEFG\n设置 · 首页 · 返回", "The world is full of stories.\nMake time for a little reading.\n0123456789  ABCDEFG\nSettings · Home · Back", "山川湖海，萬物有聲。\n閱讀，讓每一刻更從容。\n0123456789  ABCDEFG\n設定 · 首頁 · 返回") \
    X(SETTINGS_FONT_APPLY, "应用", "Apply", "應用程式") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_TRY_AGAIN, "暂时无法应用，请重试", "Unable to apply. Try again.", "暫時無法套用，請重試") \
    X(SETTINGS_FONT_UNABLE_TO_PREVIEW_TRY_AGAIN, "暂时无法预览，请重试", "Unable to preview. Try again.", "暫時無法預覽，請重試") \
    X(SETTINGS_FONT_NOT_ENOUGH_MEMORY_TRY_AGAIN_LATER, "内存暂不足，请稍后重试", "Not enough memory. Try again later.", "記憶體暫不足，請稍後重試") \
    X(SETTINGS_FONT_SYSTEM_FONT, "系统字体", "System font", "系統字型") \
    X(SETTINGS_FONT_UNABLE_TO_APPLY_THE_FONT_TRY_AGAIN, "无法应用字体，请重试", "Unable to apply the font. Try again.", "無法套用字型，請重試") \
    X(SETTINGS_FONT_FONT_UNAVAILABLE_CHECK_THE_FONT_FILE, "字体不可用，请检查字体文件", "Font unavailable. Check the font file.", "字型不可用，請檢查字型檔案") \
    X(SETTINGS_FONT_UNABLE_TO_READ_THE_FONT_LIST_TRY_AGAIN_LATER, "暂时无法读取字体列表，请稍后重试", "Unable to read the font list. Try again later.", "暫時無法讀取字型清單，請稍後重試") \
    X(SETTINGS_FONT_AVAILABLE_FONTS, "可用字体", "Available fonts", "可用字型") \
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
    X(SETTINGS_4G_SIGNAL, "4G 信号", "4G signal", "4G 訊號") \
    X(SETTINGS_WI_FI_SIGNAL, "Wi-Fi 信号", "Wi-Fi signal", "Wi-Fi 訊號") \
    X(SETTINGS_CONNECTION_MODE, "连接方式", "Connection mode", "連線方式") \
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
    X(ASSISTANT_NE_AI, "网易AI", "NE AI", "網易AI") \
    X(ASSISTANT_BW_AI, "百问AI", "BW AI", "百問AI") \
    X(ASSISTANT_HOLD_TO_TALK, "长\n按\n对\n话", "Hold\nto talk", "長\n按\n對\n話") \
    X(ASSISTANT_HELLO_I_M_YOUR_AI_ASSISTANT, "你好，\n我是你的智能助手", "Hello,\nI'm your AI assistant", "你好，\n我是你的智慧助手") \
    X(ASSISTANT_HOW_CAN_I_HELP_YOU, "有什么可以帮你？", "How can I help you?", "有什麼可以幫你？") \
    X(COMMON_WIFI, "Wi-Fi", "Wi-Fi", "Wi-Fi") \
    X(COMMON_CELLULAR_4G, "4G", "4G", "4G") \
    X(COMMON_VCOM, "VCOM", "VCOM", "VCOM") \
    X(WORKBUDDY_TITLE, "WorkBuddy", "WorkBuddy", "WorkBuddy")

// 构建时导出，网页及协议文案不进入固件运行时语言指针表。
#define LANG_EXTERNAL_LITERAL_LIST(X) \
    X(SD_UPLOAD_CONVERSION_HINT_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the tools at %s, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_EN, "\xEF\xBB\xBF" "Before uploading books and fonts, convert them with the appropriate tools, then copy them into the corresponding SD folders. This can greatly improve book open efficiency and reading experience.\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过此网站 %s 的工具转换后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_ZH, "\xEF\xBB\xBF" "书籍和字体在上传前建议经过转换工具处理后再上传到SD对应目录中，可大幅提升书籍打开效率和阅读体验。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_TW, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過此網站 %s 的工具轉換後再上傳到 SD 對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
    X(SD_UPLOAD_CONVERSION_HINT_NO_LINK_TW, "\xEF\xBB\xBF" "書籍和字型在上傳前建議經過轉換工具處理後再上傳到 SD 對應目錄中，可大幅提升書籍開啟效率和閱讀體驗。\r\n") \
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
    X(MCP_TOOL_CHECKLIST_ADD, "Add a todo item to the daily checklist. Use when the user asks to add, create or remember a task, todo or reminder item. plan_date format YYYY-MM-DD and plan_time format HH:MM; leave empty when not specified.\n新增待辦事項到每日清單。當使用者要求新增、建立或記下待辦事項時使用。plan_date 格式 YYYY-MM-DD、plan_time 格式 HH:MM，未指定時留空。") \
    X(MCP_TOOL_CHECKLIST_LIST, "List the daily checklist items with their ids, titles, dates and status. Call this first when you need an item id to complete or delete.\n列出每日清單項目，包含 id、標題、日期與狀態。需要項目 id 來完成或刪除時，先呼叫這個工具。") \
    X(MCP_TOOL_CHECKLIST_COMPLETE, "Mark a daily checklist item as completed by its id. Get the id from self.checklist.list first if unknown.\n依 id 將每日清單項目標記為完成。id 不明時先用 self.checklist.list 查詢。") \
    X(MCP_TOOL_CHECKLIST_DELETE, "Delete a daily checklist item by its id. Get the id from self.checklist.list first if unknown.\n依 id 刪除每日清單項目。id 不明時先用 self.checklist.list 查詢。") \
    X(MCP_ERROR_INVALID_TOOL_ARGUMENTS, "工具参数无效，请检查请求。Invalid tool arguments.") \
    X(MCP_ERROR_TOOL_EXECUTION_FAILED_PLEASE_RETRY, "工具执行失败，请重试。Tool execution failed. Please retry.")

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
    X(WEB_FILEMAN_WAITING, "等待中", "Waiting", "等待中") \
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
    X(WEB_FILEMAN_CANCELLING, "取消中", "Cancelling", "取消中") \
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
    X(WEB_FILEMAN_TEXT, "。", ".", "。")

static const WeatherPhenom kPhenoms[] = {
    {"00", "晴", "Sunny", "Clear", "晴"},
    {"01", "多云", "Cloudy", "Cloudy", "多雲"},
    {"02", "阴", "Overcast", "Overcast", "陰"},
    {"03", "阵雨", "Shower", "Shower", "陣雨"},
    {"04", "雷阵雨", "Thundershower", "Thundershower", "雷陣雨"},
    {"05", "雷阵雨伴有冰雹", "Thundershower with hail", "Thundershower with hail", "雷陣雨伴有冰雹"},
    {"06", "雨夹雪", "Sleet", "Sleet", "雨夾雪"},
    {"07", "小雨", "Light rain", "Light rain", "小雨"},
    {"08", "中雨", "Moderate rain", "Moderate rain", "中雨"},
    {"09", "大雨", "Heavy rain", "Heavy rain", "大雨"},
    {"10", "暴雨", "Storm", "Storm", "暴雨"},
    {"11", "大暴雨", "Heavy storm", "Heavy storm", "大暴雨"},
    {"12", "特大暴雨", "Severe storm", "Severe storm", "特大暴雨"},
    {"13", "阵雪", "Snow flurry", "Snow flurry", "陣雪"},
    {"14", "小雪", "Light snow", "Light snow", "小雪"},
    {"15", "中雪", "Moderate snow", "Moderate snow", "中雪"},
    {"16", "大雪", "Heavy snow", "Heavy snow", "大雪"},
    {"17", "暴雪", "Snowstorm", "Snowstorm", "暴雪"},
    {"18", "雾", "Fog", "Fog", "霧"},
    {"19", "冻雨", "Ice rain", "Ice rain", "凍雨"},
    {"20", "沙尘暴", "Duststorm", "Duststorm", "沙塵暴"},
    {"21", "小到中雨", "Light to moderate rain", "Light to moderate rain", "小到中雨"},
    {"22", "中到大雨", "Moderate to heavy rain", "Moderate to heavy rain", "中到大雨"},
    {"23", "大到暴雨", "Heavy rain to storm", "Heavy rain to storm", "大到暴雨"},
    {"24", "暴雨到大暴雨", "Storm to heavy storm", "Storm to heavy storm", "暴雨到大暴雨"},
    {"25", "大暴雨到特大暴雨", "Heavy to severe storm", "Heavy to severe storm", "大暴雨到特大暴雨"},
    {"26", "小到中雪", "Light to moderate snow", "Light to moderate snow", "小到中雪"},
    {"27", "中到大雪", "Moderate to heavy snow", "Moderate to heavy snow", "中到大雪"},
    {"28", "大到暴雪", "Heavy snow to snowstorm", "Heavy snow to snowstorm", "大到暴雪"},
    {"29", "浮尘", "Dust", "Dust", "浮塵"},
    {"30", "扬沙", "Sand", "Sand", "揚沙"},
    {"31", "强沙尘暴", "Sandstorm", "Sandstorm", "強沙塵暴"},
    {"32", "浓雾", "Dense fog", "Dense fog", "濃霧"},
    {"33", "龙卷风", "Tornado", "Tornado", "龍捲風"},
    {"34", "弱高吹雪", "Weak high blow snow", "Weak high blow snow", "弱高吹雪"},
    {"35", "轻雾", "Mist", "Mist", "輕霧"},
    {"49", "强浓雾", "Heavy dense fog", "Heavy dense fog", "強濃霧"},
    {"53", "霾", "Haze", "Haze", "霾"},
    {"54", "中度霾", "Moderate haze", "Moderate haze", "中度霾"},
    {"55", "重度霾", "Severe haze", "Severe haze", "重度霾"},
    {"56", "严重霾", "Hazardous haze", "Hazardous haze", "嚴重霾"},
    {"57", "大雾", "Heavy fog", "Heavy fog", "大霧"},
    {"58", "特强浓雾", "Extra-heavy dense fog", "Extra-heavy dense fog", "特強濃霧"},
    {"301", "雨", "Rain", "Rain", "雨"},
    {"302", "雪", "Snow", "Snow", "雪"},
};

enum class LangStringId : size_t {
#define LANG_ENUM(name, zh, en, tw) name,
    LANG_STRING_LIST(LANG_ENUM)
#undef LANG_ENUM
        kCount,
};

static constexpr size_t kLangStringCount = static_cast<size_t>(LangStringId::kCount);

static const char* const kLangZh[kLangStringCount] = {
#define LANG_ZH(name, zh, en, tw) zh,
    LANG_STRING_LIST(LANG_ZH)
#undef LANG_ZH
};

static const char* const kLangEn[kLangStringCount] = {
#define LANG_EN(name, zh, en, tw) en,
    LANG_STRING_LIST(LANG_EN)
#undef LANG_EN
};

static const char* const kLangTw[kLangStringCount] = {
#define LANG_TW(name, zh, en, tw) tw,
    LANG_STRING_LIST(LANG_TW)
#undef LANG_TW
};

const char* LangCode = LANG_DEFAULT_CODE;

const char* LangBookHomeLabel(bool chinese) {
    const size_t index = static_cast<size_t>(LangStringId::BOOK_TOC_HOME);
    if (!chinese) {
        return kLangEn[index];
    }
    return std::strcmp(LangCode, "zh-TW") == 0 ? kLangTw[index] : kLangZh[index];
}

#define LANG_DECL(name, zh, en, tw) const char* LangString_##name = "";
LANG_STRING_LIST(LANG_DECL)
#undef LANG_DECL

static const char* LangNormalizeCode(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return "zh-CN";
    }
    if (code != nullptr && (std::strcmp(code, "zh-TW") == 0 || std::strcmp(code, "zh-Hant") == 0)) {
        return "zh-TW";
    }
    return "en-US";
}

static const char* const* LangLiteralsFor(const char* code) {
    if (code != nullptr && std::strcmp(code, "zh-CN") == 0) {
        return kLangZh;
    }
    if (code != nullptr && std::strcmp(code, "zh-TW") == 0) {
        return kLangTw;
    }
    return kLangEn;
}

bool LangIsChinese() {
    return LangCode != nullptr &&
           (std::strcmp(LangCode, "zh-CN") == 0 || std::strcmp(LangCode, "zh-TW") == 0);
}

bool LangIsTraditional() {
    return LangCode != nullptr && std::strcmp(LangCode, "zh-TW") == 0;
}

static const char** const kLangTargets[] = {
#define LANG_TARGET(name, zh, en, tw) &LangString_##name,
    LANG_STRING_LIST(LANG_TARGET)
#undef LANG_TARGET
};

static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangZh) / sizeof(kLangZh[0]));
static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangEn) / sizeof(kLangEn[0]));
static_assert(sizeof(kLangTargets) / sizeof(kLangTargets[0]) == sizeof(kLangTw) / sizeof(kLangTw[0]));

static void LangApplyLiterals(const char* const* literals) {
    for (size_t i = 0; i < sizeof(kLangTargets) / sizeof(kLangTargets[0]); ++i) {
        *kLangTargets[i] = literals[i];
    }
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
            Settings settings("ui", true);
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
    const char* normalized = LangNormalizeCode(code);
    const bool changed = (LangCode == nullptr) || (std::strcmp(LangCode, normalized) != 0);
    LangApplyLiterals(LangLiteralsFor(normalized));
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
    Settings settings("ui", false);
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
        if (std::strcmp(text, p.zh) == 0 || std::strcmp(text, p.tw) == 0 || std::strcmp(text, p.en_day) == 0 ||
            std::strcmp(text, p.en_night) == 0) {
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
