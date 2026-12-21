<h1 align="center">MonetVoice // GPT-SoVITS v2</h1>
<p align="center"><em>在本地调一个声音，用它对话，或者让几个角色一起读完一本书。</em></p>
<p align="center">
<img alt="platform Windows" src="https://img.shields.io/badge/platform-Windows-40566b?style=flat-square">
<img alt="stack Qt 6 + Python" src="https://img.shields.io/badge/stack-Qt%206%20%2B%20Python-52665e?style=flat-square">
<img alt="license GPLv3" src="https://img.shields.io/badge/license-GPLv3-665c50?style=flat-square">
</p>
<p align="center">简体中文 &nbsp; / &nbsp; <a href="README.en.md">English</a></p>
<p align="center"><a href="#features">功能</a> &nbsp; · &nbsp; <a href="#demo">演示</a> &nbsp; · &nbsp; <a href="#build">构建与测试</a> &nbsp; · &nbsp; <a href="#license">许可</a></p>

<p align="center">
<a href="assets/view-1.png"><img src="assets/view-1.png" width="92%" alt="MonetVoice 1"></a>
</p>

<a id="features"></a>

MonetVoice 是我在 Windows 上做的本地 AI 语音工作台。它默认用 **GPT-SoVITS v2** 合成声音。可以只输入一句话听效果，也可以接上语音识别和对话模型，戴上耳机连续聊，或者给整本书分配旁白和角色。

当前展示的是 **MonetVoice 3.2**。工程默认适配的整合包是 **GPT-SoVITS-v2-240821**。3.2 是桌面程序的版本，v2 是语音模型的版本。

## 让同一个角色读出两种语气

先准备一段有权使用的 3 到 10 秒单人干声，填入准确原文，在「语音调优」里试听并绑定到角色。给同一个角色分别准备开心、温柔两种参考后，可以在语音台试读这段话。

> [开心] 雨停了，我们去海边拍照吧！<br>
> [温柔] 带上相机，慢慢走，等一场日落。

标签用来选参考音频，朗读时会去掉。缺少对应情绪的录音时，角色会沿用默认参考。按 **Enter** 朗读，**Esc** 打断，满意了就把最近一次合成保存成 WAV。

## 哪些部分可以换

- **合成声音。** 可以导入兼容的 GPT-SoVITS v2 角色权重，分别调整语速、停顿、温度和 Top-K。短提示可以用 Windows SAPI，本地试听也可以选 Kokoro INT8。
- **听懂语音。** 中文流式识别用 Zipformer，边说边显示字幕。流式结果不可用时，可以回退到 FunASR 整句识别。
- **生成回复。** 对话模型单独配置。可以接本机 Ollama，也可以使用兼容的远程接口。换对话模型时可以保留原来的声音。
- **接入自己的程序。** 本地服务提供 HTTP 接口。配套 Python SDK 可以列出音色、转写音频、接收分段合成的 PCM 音频流，或取消正在进行的朗读。

## 对话和长篇朗读

按 **Space** 开始或结束一轮录音，**Ctrl+M** 切换连续通话。模型生成第一句后就可以开始合成，后面的句子继续准备。想查一轮回复为什么慢，可以在「引擎与统计」里分别看停说判定、模型首字、首段音频和播放断流。

有声书工坊支持 TXT、Markdown、EPUB 和 DOCX。先预览章节和对白，核对谁读哪一句，再分章导出 MP3、M4B 或 WAV。

<p align="center">
<a href="assets/view-2.png"><img src="assets/view-2.png" width="48%" alt="角色调音"></a>
<a href="assets/view-4.png"><img src="assets/view-4.png" width="48%" alt="有声书章节"></a>
</p>

[语音台](assets/view-1.png) · [实时对话](assets/view-3.png)

**本地运行的范围** 取决于所选引擎。远程对话接口会收到对话内容，Edge 在线语音会收到待朗读文本。模型权重、运行环境和参考录音均需另行准备。

<a id="demo"></a>

<details>
<summary>演示 · GIF</summary>

![MonetVoice · 演示](assets/tour.gif)

*动图展示语音台、调音、对话和有声书。台词和章节是演示数据，GIF 不含声音。*

</details>

<a id="build"></a>

## 构建与测试

[src](src) · [backend](backend) · [sdk](sdk)

桌面端用 VS 2022 x64 开发者 PowerShell、CMake、Ninja 和 Qt 6.6.2 MSVC 构建。另备 GPT-SoVITS-v2-240821，把 MONETVOICE_GSV_ROOT 指向含 runtime/python.exe 的整合包根目录。权重和参考录音需自行准备。添加合成引擎可从 [提供器接口](backend/speech_providers.py) 入手。Edge 语音仅在配置 MONETVOICE_EDGE_TOKEN 后注册。

~~~powershell
$env:Path = "C:\Qt\6.6.2\msvc2019_64\bin;$env:Path"
.\scripts\build.cmd -DCMAKE_PREFIX_PATH=C:/Qt/6.6.2/msvc2019_64
ctest --test-dir build-release --output-on-failure
python -m unittest discover -s tests
~~~

<a id="license"></a>

## 许可

项目源码按 [GNU GPL v3.0](LICENSE)（GPL-3.0-only）发布。分发修改版时，请按许可提供对应源码。第三方组件保留各自的许可。

[安全与隐私](SECURITY.md)
