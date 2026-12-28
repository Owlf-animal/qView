# qView 分支改动要求：嵌进另一个程序的窗口里看图

仓库：https://github.com/Owlf-animal/qView （master，写这份要求时看的是 6debbe4，2026-12-28）。
下面的文件名、函数名是照这个提交写的，之后有改动时以现在的代码为准。

## 要做成什么

TextKit 是一个 Windows 桌面程序（Rust，Win32），它的「资料库」窗口左边是文件树，右边是预览。希望右边直接用 qView 看图：

- TextKit 启动 qView 时，把右边那块的窗口句柄和一个管道名交给它，qView 就画在那块里，没有自己的标题栏、边框。
- 在树里换一个文件，TextKit 从管道发一句「打开这个文件」，qView 换图，不重新启动。
- 在图上翻到下一张时，qView 从管道报一句现在是哪个文件，树里跟着选中。

mpv 的 `--wid` 加 `--input-ipc-server` 就是这种做法，TextKit 放音视频已经这样用了。

**最要紧的一条：不带下面两个参数启动时，qView 和现在完全一样。** 所有改动都只在内嵌时起作用。

只做 Windows；别的系统上这两个参数可以不认，但要能照常编译。

## 一、启动参数

```
qView.exe --wid=<窗口句柄> --ipc=<管道全名> [--embed-bg=#RRGGBB] [文件]
```

| 参数 | 说明 |
|---|---|
| `--wid` | 宿主窗口的 HWND，十进制 |
| `--ipc` | 管道全名，如 `\\.\pipe\textkit-qview-1234-5678`。qView 建管道，TextKit 来连 |
| `--embed-bg` | 可选。只在这一次用这个底色，不写进设置。开着时在设置里改底色，照常保存，这个窗口仍用传进来的颜色 |
| 文件 | 可选。没有时先空着，等管道里的命令 |

- `--wid`、`--ipc` 必须一起给；只给一个、句柄无效（`IsWindow`）、管道建不起来时，直接退出，退出码不是 0，**不弹任何提示框**。参数不对是 2，管道不行是 3（同名的管道已经存在也算），嵌不进去是 4。
- 参数里的文件显示出来以后也报 `file`（打不开报 `error`），`id` 写 `null`。TextKit 连上得晚也不会漏，`ready` 以后马上补报。
- TextKit 是 Per-Monitor V2（清单里写的），读写管道在单独的线程里，不在界面线程上等。
- 要在构造 `QVApplication` 以前就知道是不是内嵌（`main.cpp` 现在是先构造再解析参数），因为构造函数里会检查更新。

## 二、内嵌时的窗口

1. 是宿主窗口的子窗口（`WS_CHILD`），没有标题栏、边框、菜单栏，任务栏、Alt+Tab 里没有它。
   两种做法都写，用一个临时参数 `--embed-mode=1`、`--embed-mode=2` 切换（不写是 1），在 Windows 11 上一次试完，留下好的，另一种和这个参数一起删掉：`QWindow::fromWinId()` 加 `windowHandle()->setParent()`；或者建窗口以前给它设 `_q_embedded_native_parent_handle` 属性。
   宿主那块要带 `WS_CLIPCHILDREN`，不然 TextKit 重画自己时会盖到图上，看起来就是闪。
2. 启动时铺满宿主的客户区。之后大小由 TextKit 用 `SetWindowPos` 改，qView 跟着重新排。
3. 从不自己改大小、位置：`MainWindow::setWindowSize()` 在内嵌时直接返回（手动的「匹配图片大小」也一样）。
   Windows 换 DPI 时 Qt 会自己把子窗口再放大一次，内嵌时要改回 TextKit 给的大小。
4. 出现时、换图时都不抢键盘焦点；鼠标点到图上才拿焦点。`newWindow()` 里的 `raise()` 不做。
5. 不往设置里写和这次内嵌有关的东西：
   - 不读也不存 `geometry`（构造函数、`closeEvent`）；
   - 不记「最近打开」（`qvgraphicsview.cpp` 里调 `addFileToRecentsList` 的地方）；
   - 不弹欢迎窗口，也不把 `firstlaunch` 记成看过；
   - 不检查更新。
6. 其余设置照用户自己的来：缩放方式、滚轮动作、棋盘格、快捷键、颜色空间、语言。
7. 不接受拖进来的文件（窗口和 `graphicsView` 都不接），拖放由 TextKit 处理。Qt 给每个窗口都登记了拖放目标，要撤掉（`RevokeDragDrop`），不然 TextKit 收不到。

## 三、内嵌时要停用的功能

菜单里不显示，快捷键也不起作用：

| 停用 | 原因 |
|---|---|
| `newwindow`、`closewindow`、`closeallwindows`、`quit` | 开关由 TextKit 管 |
| `toggletitlebar`、`windowontop`、`matchimagesize` | 它不是独立窗口 |
| `open`、`openurl`、`paste`、最近打开的菜单 | 看哪个文件由树决定 |
| `rename`、`delete`、`deletepermanent`、`undo` | TextKit 有自己的，要同时更新链接、能撤销 |
| `about`、`welcome`、检查更新 | 用不上 |

- `fullscreen`（菜单、快捷键、双击动作 `ToggleFullScreen`）：不全屏，改成报一条 `open-window`（见第四节），由 TextKit 另开一个独立的 qView。
- 双击、拖动、中键设成 `ToggleTitlebarHidden`、`MoveWindow` 的，内嵌时当作没有设。特别是 `startSystemMove()` 不能调，会把宿主窗口拖走。
- 留着的：缩放、旋转、翻转、上一张下一张、动图的播放控制、多页、复制、打开方式、在资源管理器中显示、文件信息、幻灯片、排序、设置、自定义命令。

## 四、管道

- qView 用 `QLocalServer` 建管道（`listen()` 可以直接给 `\\.\pipe\` 开头的全名；已经链接了 `network`）。只许当前用户连（`QLocalServer::UserAccessOption`），只接一个连接。
- UTF-8，一行一条 JSON，用 `\n` 结尾。收到不认识的命令、不是 JSON 的行，忽略，不断开。
- 一次可能收到半行，也可能收到好几行，要自己攒够一行再处理。

### TextKit → qView

| 命令 | 说明 |
|---|---|
| `{"cmd":"open","id":12,"file":"D:\\图\\a.psd"}` | 打开。`id` 每次加一。连着来很多条时只管最后一条，前面没读完的不用报 |
| `{"cmd":"clear","id":13}` | 清空，停下动图。不再占用任何文件以后回一条 `cleared`。旁边的文件也一样要先 `clear` 才能删除、改名：qView 会在后台预读前后几张 |
| `{"cmd":"quit"}` | 退出，不问任何问题 |

同一个文件再发一次 `open`：文件改过就重新读。

### qView → TextKit

| 事件 | 什么时候 |
|---|---|
| `{"event":"ready","protocol":1,"version":"8.0","hwnd":123456}` | 连上以后的第一条。`hwnd` 是 qView 的那个子窗口，十进制 |
| `{"event":"file","id":12,"file":"D:\\图\\a.psd","width":4000,"height":3000,"frames":1,"index":3,"count":27}` | 图片显示出来了。`index` 从 1 数起；0 表示它不在文件夹的列表里（比如用户在设置里关掉了这种扩展名） |
| `{"event":"error","id":12,"file":"D:\\图\\a.psd","message":"……"}` | 打不开。内嵌时自己不画报错的文字，TextKit 收到以后换成它自带的看图 |
| `{"event":"cleared","id":13}` | 清空做完，文件已经放开。TextKit 收到以后才删除、改名 |
| `{"event":"zoom","percent":87.5}` | 缩放变了（标题栏没有了，由 TextKit 显示）。每次 `file` 以后一定跟一条，和上一张一样也报。已经合并，每秒最多约 20 条 |
| `{"event":"open-window","file":"D:\\图\\a.psd"}` | 用户双击或按了全屏。没有图的时候不报 |
| `{"event":"key","key":"Esc","mods":["ctrl","shift","alt"]}` | 见下面 |

- `file`、`error` 里的 `id`：由命令打开的写那条命令的 `id`；用户在图上翻过去的写 `null`。TextKit 靠它分辨要不要改树里的选中，写错会来回跳。
- 现成的位置：`MainWindow::fileChanged()`，成功和出错都会走到这里；出错时 `getCurrentFileDetails().errorData` 有值；关闭图片时也会走到，那时不报。缩放在 `MainWindow::zoomLevelChanged()`。
- `key`：焦点在 qView 里时，Esc、Tab、Shift+Tab，和 qView 没有给它设功能的按键（字母、数字、F1 到 F12、方向键、带 Ctrl 的组合），报给 TextKit。用 Qt 的键名（`QKeySequence(key).toString(QKeySequence::PortableText)` 不带修饰键的部分）。qView 自己用到的不报，眼下用不上的也不报（比如没有动图时的 P）。`mods` 只列按着的，没有就是空数组。
  - 这个函数给的名字里，Esc 是 `Esc`（不是 `Escape`），另外常用的有 `Tab`、`Return`、`Enter`（小键盘）、`Space`、`Backspace`、`Del`、`Ins`、`Home`、`End`、`PgUp`、`PgDown`、`Left`、`Right`、`Up`、`Down`。
  - Shift+Tab 报 `Tab` 加 `shift`，不用 Qt 的 `Backtab`。
  - 按住不放会连着报。
  - 方向键和 PgUp、PgDown 没有设功能时：图比窗口大，就在 qView 里滚动，不报；滚不动才报。

## 五、什么时候自己退出

有一条成立就退出，不能留下看不见的进程：

- 收到 `quit`；
- 管道断开；
- 启动 15 秒还没有人连；
- 宿主窗口没有了（`IsWindow` 为假，可以每几秒看一次；宿主销毁时子窗口会一起被系统销毁，这时不能崩溃）。

正常退出最多等 2 秒，还没退完（比如正在解一张特别大的图，或者开着系统的对话框）就直接结束进程。

## 六、让 TextKit 不启动就能认出来

原版 qView 遇到不认识的参数会弹出报错框，所以 TextKit 启动以前要先看 exe 支不支持。

在 exe 的版本信息（VERSIONINFO）里加一个标记：`Comments` 写 `embed-protocol=1`。`qView.pro` 里试 `QMAKE_TARGET_COMMENTS`；如果用的 qmake 不认，就自己写 `.rc`。编译出来以后用下面这句核对，要能看到标记：

```powershell
(Get-Item .\qView.exe).VersionInfo.Comments
```

以后协议有不兼容的改动时，这里和 `ready` 里的数字一起加一。

## 七、验收

测试宿主在 `tests/embedhost`，不等 TextKit 也能试：左边是文件列表（当作树）和按钮，右边一块当宿主，下面列出收到的事件。没有嵌东西的地方是洋红色，漏出来一眼能看到。

- 把 `embedhost.exe` 和 `qView.exe` 放在同一个文件夹里，双击就能用。GitHub Actions 编 Windows x64 时会一起编出来，在单独的 `embedhost-…` 里。
- 「自动检查」按下面的编号逐条跑能自动查的部分，只比对设置，不改设置。命令行是 `embedhost.exe --auto --report 结果.txt qView.exe`，两种嵌法都跑，退出码是没过的条数。GitHub Actions 里也会跑一遍，结果在那次运行的 Summary 里。
- 自动查不了的：1 的窗口位置和最近打开、2 的 Alt+Tab、6 的闪烁、7 的双屏、13。

在 Windows 11 上逐条试，**没有条件试的要写明「没有试」，不要写成通过**：

1. 不带参数启动、直接打开文件、从资源管理器双击：和改以前一样，窗口位置、最近打开都照常记。
2. 内嵌启动：没有标题栏，任务栏里没有它；键盘焦点还在宿主里。
3. 连着快速发 30 条 `open`：最后停在最后一张，`id` 对得上，不闪出别的窗口。
4. JPG、PNG（带透明）、SVG、GIF、多页 TIFF、PSD、WebP、HEIC、AVIF、EXR 各开一个；文件名带中文、空格、`#`、`%` 的，路径超过 260 个字的。
5. 损坏的图片：报 `error`，不弹框、不画报错文字；接着开一张好的，正常。
6. 宿主反复改大小：图跟着重新适应，不闪、不留黑边。
7. 两块缩放不同的屏（如 100% 和 200%）：宿主从一块拖到另一块，图清楚，大小对，鼠标位置对得上。
8. 图上按左右键或滚轮翻页（照用户的设置）：报 `file`，`id` 是 `null`。
9. 按住 Ctrl 拖动、双击、按 F11：宿主窗口不动、不全屏，后两个报 `open-window`。
10. 发 `clear` 以后，刚才那个文件（包括正在放的 GIF）能在资源管理器里删除、改名。
11. 发 `quit`、强行结束宿主、只断开管道：三种情况进程都在几秒内消失，不弹框。
12. 内嵌用过以后再单独启动 qView：窗口位置、最近打开没有被改动。
13. 在右键菜单里打开「设置」、改底色：能打开、能保存，设置窗口不会躲到宿主后面。
