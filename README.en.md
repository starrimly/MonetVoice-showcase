<h1 align="center">MonetVoice // GPT-SoVITS v2</h1>
<p align="center"><em>Tune a local voice for live conversation or cast several voices in an audiobook.</em></p>
<p align="center">
<img alt="platform Windows" src="https://img.shields.io/badge/platform-Windows-40566b?style=flat-square">
<img alt="stack Qt 6 + Python" src="https://img.shields.io/badge/stack-Qt%206%20%2B%20Python-52665e?style=flat-square">
<img alt="license GPLv3" src="https://img.shields.io/badge/license-GPLv3-665c50?style=flat-square">
</p>
<p align="center"><a href="README.md">简体中文</a> &nbsp; / &nbsp; English</p>
<p align="center"><a href="#features">Features</a> &nbsp; · &nbsp; <a href="#demo">Demo</a> &nbsp; · &nbsp; <a href="#build">Build</a> &nbsp; · &nbsp; <a href="#license">License</a></p>

<p align="center">
<a href="assets/view-1.png"><img src="assets/view-1.png" width="92%" alt="MonetVoice 1"></a>
</p>

<a id="features"></a>

MonetVoice is a local, extensible AI voice studio for Windows. **GPT-SoVITS v2** supplies the default voice synthesis. Use it to hear one line, connect a recognizer and a language model for live conversation, or cast a narrator and several characters for an audiobook.

The desktop app shown here is **MonetVoice 3.2**. Its default engine setup targets the **GPT-SoVITS-v2-240821** distribution. The app and the voice model have separate version numbers.

## One voice, two deliveries

Start with a clean, authorized recording of one speaker, 3 to 10 seconds long. Enter the exact transcript and preview it in voice tuning. Bind a cheerful reference and a gentle one to the same character, then try these lines in the studio.

> [开心] 雨停了，我们去海边拍照吧！<br>
> [温柔] 带上相机，慢慢走，等一场日落。

The speaker starts with an excited invitation to the beach, then slows down to suggest waiting for sunset. Tags select a reference and are removed before speech. Missing emotions fall back to the default recording. Press **Enter** to speak, **Esc** to interrupt, or save the latest take as WAV.

## What you can change

- **Synthesis.** Import compatible GPT-SoVITS v2 character weights and tune speed, pauses, temperature and Top-K. Windows SAPI works for short prompts. Kokoro INT8 is another local option.
- **Recognition.** Zipformer produces live Chinese captions. If streaming recognition is unavailable, FunASR can transcribe a complete utterance.
- **Conversation.** Connect local Ollama or a compatible remote endpoint. You can change the language model and keep the same voice.
- **Integration.** The local HTTP service and companion Python SDK let other programs list voices, transcribe audio, receive streamed PCM and interrupt synthesis.

## Conversations and long reads

Press **Space** to start or finish an utterance and **Ctrl+M** for continuous conversation. Synthesis can begin as soon as the first sentence arrives. The timing view separates silence detection, first model output, first audio and playback gaps.

For TXT, Markdown, EPUB and DOCX, preview the chapters and check who reads each line before exporting MP3, M4B or WAV.

<p align="center">
<a href="assets/view-2.png"><img src="assets/view-2.png" width="48%" alt="Voice settings"></a>
<a href="assets/view-4.png"><img src="assets/view-4.png" width="48%" alt="Audiobook chapters"></a>
</p>

[Speech studio](assets/view-1.png) · [Live conversation](assets/view-3.png)

**What stays local depends on your choices.** Remote chat services receive conversation content. Edge online speech receives the text to read aloud. Model weights, runtimes and reference recordings are separate dependencies.

<a id="demo"></a>

<details>
<summary>Demo · GIF</summary>

![MonetVoice · Demo](assets/tour.gif)

*The silent tour uses fictional dialogue and chapters.*

</details>

<a id="build"></a>

## Build

[src](src) · [backend](backend) · [sdk](sdk)

Build in VS 2022 x64 Developer PowerShell with CMake, Ninja and Qt 6.6.2 for MSVC. Set MONETVOICE_GSV_ROOT to the GPT-SoVITS-v2-240821 folder containing runtime/python.exe. Supply your own weights and reference audio. Start with the [provider interface](backend/speech_providers.py) to add a synthesizer. Edge speech requires MONETVOICE_EDGE_TOKEN.

~~~powershell
$env:Path = "C:\Qt\6.6.2\msvc2019_64\bin;$env:Path"
.\scripts\build.cmd -DCMAKE_PREFIX_PATH=C:/Qt/6.6.2/msvc2019_64
ctest --test-dir build-release --output-on-failure
python -m unittest discover -s tests
~~~

<a id="license"></a>

## License

Project source is licensed under [GNU GPL v3.0](LICENSE) (GPL-3.0-only). Provide corresponding source when distributing modified builds, as required by the license. Third-party components retain their own licenses.

[Security](SECURITY.md)
