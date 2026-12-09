// FreeType 模块注册清单，按 FT_USE_MODULE 协议多次包含，不设置头文件保护。
// 阅读与字体转换使用普通栅格化；保留 TrueType/OpenType、CFF、提示与位图渲染，不注册未使用的 SDF 渲染器。
FT_USE_MODULE(FT_Module_Class, autofit_module_class)
FT_USE_MODULE(FT_Driver_ClassRec, tt_driver_class)
FT_USE_MODULE(FT_Driver_ClassRec, cff_driver_class)
FT_USE_MODULE(FT_Module_Class, psaux_module_class)
// zh-TW fork 決策（89.20）：停用 psnames 回收約 63.5KB app 空間。裝置未呼叫字形名稱 API，
// 思源宋/黑等 CID-keyed CFF 字型走 cmap 不受影響；僅非 CID 純 CFF 字型無法開啟。
// 還原方式：補回 FT_USE_MODULE(FT_Module_Class, psnames_module_class) 一行。
FT_USE_MODULE(FT_Module_Class, pshinter_module_class)
FT_USE_MODULE(FT_Module_Class, sfnt_module_class)
FT_USE_MODULE(FT_Renderer_Class, ft_smooth_renderer_class)
FT_USE_MODULE(FT_Renderer_Class, ft_raster1_renderer_class)
FT_USE_MODULE(FT_Renderer_Class, ft_svg_renderer_class)
