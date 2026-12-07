package com.gibox.tool

internal data class Feature(val title:String,val words:String,val page:Screen,val icon:Glyph)
internal val features = listOf(
    Feature("模组管理","Mod Management MOD 导入 启用 款式 角色 场景 风之翼 其他 加载图片 头像 名片 天空门 浪船 重新转换",Screen.Mods,Glyph.Parcel),
    Feature("辅助功能","Accessibility 隐藏用户UID 随身合成台 取消角色渐隐 加载图片比例",Screen.Accessibility,Glyph.Accessibility),
    Feature("设置","Settings 打开目录 文件夹 hash 模式 匹配 采集 完整诊断 3DMigoto 骨骼 手动转换",Screen.Settings,Glyph.Wrench),
    Feature("关于","About Version 版本 开源 许可证 查看源代码 View Source Code GitHub",Screen.About,Glyph.Info),
    Feature("调试","调试设置 Debug",Screen.Debug,Glyph.Wrench),
    Feature("关于界面设置","贴纸 角色 轮播 方向 字体 模糊 预览",Screen.AboutSettings,Glyph.Info),
    Feature("隐藏用户UID","UID 账号 隐藏",Screen.Accessibility,Glyph.Grid),
    Feature("随身合成台","合成 游戏图标",Screen.Accessibility,Glyph.Grid),
    Feature("取消角色渐隐","镜头 透明 渐隐",Screen.Accessibility,Glyph.Grid),
    Feature("加载图片比例","保持原图 铺满全屏 强制拉伸",Screen.Accessibility,Glyph.Grid),
    Feature("打开 Mods 文件夹","目录 源模组",Screen.Settings,Glyph.Folder),
    Feature("打开模型文件夹","目录 转换产物",Screen.Settings,Glyph.Parcel),
    Feature("打开骨骼库文件夹","骨骼 目录",Screen.Settings,Glyph.Person),
    Feature("运行日志","日志 错误 分享 刷新",Screen.Log,Glyph.Log),
    Feature("LSPosed 服务","模块 激活检测 作用域 框架",Screen.Home,Glyph.Check),
    Feature("hash 模式","匹配 采集 完整诊断",Screen.Settings,Glyph.Wrench),
    Feature("不使用 3DMigoto 转换","INI 逻辑 按键",Screen.Debug,Glyph.Wrench),
    Feature("一键重新转换","全部 MOD 转换",Screen.Debug,Glyph.Refresh),
    Feature("导出当前角色骨骼","导出 骨骼",Screen.Debug,Glyph.Person),
    Feature("手动转换","旧流程 骨骼 映射",Screen.Manual,Glyph.Wrench),
    Feature("逐个切换按钮","上一个 下一个 按键",Screen.Debug,Glyph.Wrench),
    Feature("分享日志文件","日志 导出",Screen.Log,Glyph.Share),
    Feature("日志级别","禁用 警告 信息 调试",Screen.Log,Glyph.Level),
    Feature("清空日志","删除日志 清除记录",Screen.Log,Glyph.Delete),
)
