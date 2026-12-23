# DeskConnect 软件间屏幕共享

单选设备时可以授权本次键鼠控制。同一网卡有 2 到 8 台已验证设备时可选择全部设备，仅允许观看。名单在开始时确定，60 秒内可加入，已加入的观看者可继续观看。设备断线或证书改变后即撤销其观看权限。

## 构建

Windows x64 使用 FFmpeg 8.1 共享库。配置 CMake 时将 DC_FFMPEG_ROOT 指向带 bin、lib、include、LICENSE.txt 的解压目录。发行构建使用 https://github.com/BtbN/FFmpeg-Builds 的 win64-lgpl-shared SDK，校验 SHA-256 并随程序部署动态库和许可。FFmpeg 项目地址为 https://ffmpeg.org/ 。

Linux 使用 pkg-config 查找 libavcodec 59 及以上、libavutil、libswscale。安装 libavcodec-dev、libavutil-dev 和 libswscale-dev 后配置。缺少 SDK 的构建继续使用 JPEG。

## 协议和排查

在原 TCP 24809 证书验证连接上通过 ALPN 协商 deskconnect-screen/5，保留原 View/1 握手。会话密钥仅经 TLS 分发。观看端经 TLS 回传 UDP 随机探测内容后，才开始发送加密 UDP 画面。AES-256-GCM 每帧使用帧号和分片序号组成的 96 位 IV，认证整个头部。序号零保留给探测，每条连接使用独立的新密钥。控制信息始终走 TLS。

每组最多八个数据分片，多片时附一个恢复分片。确认超时 65 毫秒经 TLS 补发，接收端按序号去重。连续两次超时后该设备回退到 TLS。超过 256 KiB 的视频帧直接走 TLS。解码失败可请求 JPEG 回退。

排查时可在启动前设置 DC_SHARE_TCP=1 禁用 UDP，或 DC_SHARE_JPEG=1 模拟旧版协商。观看端标题显示分辨率、编码、最近一帧使用的传输和解码帧率。帧率不能代表端到端操作延迟。
