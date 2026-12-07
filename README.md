# ComfyUI 工作流对比器

在 Windows 上查看 ComfyUI 工作流参数，或比较 A 当前与 B 目标之间的差异。原生版本是独立的 Windows x64 EXE，支持离线运行。

## 使用

1. 从 [GitHub Releases](https://github.com/emilnier/comfy-workflow-diff/releases/latest) 下载 `ComfyWorkflowDiff.exe`，双击以普通权限启动。
2. 将 JSON 或带工作流元数据的原图拖入 A 或 B，也可点击「选择文件」。只加载一份时，可从目录或画布查看节点参数。
3. 加载两份后，按 A → B 比较参数、状态及新增和删除的节点。点击操作数可筛选结果，点击画布节点可查看详情。
4. 参数支持选择和复制。可复制待办清单，或通过「导出报告」保存 UTF-8 Markdown。保存对话框首次打开 Windows「文档」。

画布支持滚轮缩放、左键平移、双击空白或按 `0` 适配视图。管理员模式下，Windows 会限制普通资源管理器向程序拖放。

## 文件与比较规则

- 支持 ComfyUI UI 工作流和 API Prompt，包括 `workflow` 与 `prompt` 包装。UI 工作流保留原布局，API Prompt 自动布局。
- 支持读取 PNG 文本块、JPEG EXIF/XMP 以及 WebP EXIF/XMP。图片只带 A1111 参数时使用生成参数摘要。与完整工作流混合时，双方按摘要比较。
- 每份输入最多 80 MiB。大整数保留十进制精度，比较区分缺失、`null`、空字符串和数字字符串。
- 优先按 ID 与类型匹配，ID 重合率低于 0.55 时再尝试按类型和标题匹配。默认比较参数与状态，可独立切换画布连线显示。

## 构建与测试

使用 MSYS2 UCRT64 x64 的 C++20 工具链及静态 zlib。默认工具链位于 `C:/msys64/ucrt64`，可用 `-Toolchain` 指定。Node.js 用于开发期对照测试。

```powershell
.\windows\build.ps1 -Tests
node --test tests/core.test.cjs native/tests/parity.test.cjs
```

输出为 `outputs/ComfyWorkflowDiff.exe`。原生源码位于 `native/`，可直接打开 `index.html` 使用旧网页版。

## 隐私

原生程序在本机解析和比较文件。报告及剪贴板会包含用户选择导出的来源名称与参数。仓库中的验证用例使用程序生成的样例，本地构建产物、测试记录和私人工作流留在 Git 忽略目录。

感谢 [ComfyUI](https://github.com/Comfy-Org/ComfyUI) 和 [ComfyUI Image Saver](https://github.com/alexopus/ComfyUI-Image-Saver) 提供工作流及元数据格式参考。
