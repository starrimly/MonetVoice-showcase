[简体中文](README.md) · **English**

![MonetVoice · Windows   /   Speech + conversation](assets/banner.svg)

# MonetVoice

Voice a scene on Windows, change the delivery between lines and interrupt a reply during live conversation.

![MonetVoice · Interface tour](assets/tour.gif)

> The dialogue and chapter are fictional. This silent tour uses no paid inference and makes no latency claim.

**Full-size screenshots**  [Start with a script](assets/view-1.png) · [Adjust pace and pauses](assets/view-2.png) · [Review a sample exchange](assets/view-3.png) · [Preview a chapter](assets/view-4.png)

## Features

| Tool | What you can do |
|---|---|
| **Speech studio** | Tag lines with emotions, pair a voice with your own reference and transcript, then save the result as WAV. |
| **Live conversation** | Use push-to-talk or continuous mode, follow streaming captions and interrupt by speaking or pressing Esc. |
| **Delivery** | Tune speed, temperature, Top-K and pauses. Compare presets or learn timing from authorized samples while preserving the original weights. |
| **Audiobooks** | Import TXT, Markdown, EPUB or DOCX, check chapters and casting, then export MP3, M4B or WAV. |
| **Diagnostics** | Compare end-of-speech, first text and first audio timings against dropouts to isolate delays. |
| **Engine choice** | Select GPT-SoVITS, Kokoro or Windows SAPI independently of a chat provider such as local Ollama. |

## Hear the first line

Select a configured local voice in the speech studio. Try the two lines below. Distinct delivery depends on having matching reference recordings for the voice.

> [开心]雨停了，我们去拍照吧！[温柔]不用赶，慢慢来。

The first tag asks for a cheerful invitation to take photos. The second asks for a gentle reassurance. Press **Enter** to speak or **Esc** to stop. Save the latest synthesis as WAV. Use only your own recordings or voices you have explicit permission to use.

## Try a conversation

Connect local Ollama or configure a compatible chat service. In live conversation, press **Space** to begin and end recording. **Ctrl+M** toggles continuous conversation. The latency view in engine statistics measures time from end of speech to first playback, including silence detection.

## What leaves the computer

The Qt client captures and plays audio. A local Python service runs recognition and synthesis. GPT-SoVITS v2 requires a separate runtime, weights and reference recordings. System voices and an optional Kokoro installation are also available. Remote chat providers receive conversation content. Online speech providers receive text to read aloud. Check both choices before using private material.


### Inside the app

<p align="center">
<a href="assets/view-1.png"><img src="assets/view-1.png" width="48%" alt="Start with a script"></a>
<a href="assets/view-4.png"><img src="assets/view-4.png" width="48%" alt="Preview a chapter"></a>
</p>

---

This preview contains documentation only. The walkthrough assumes an existing development build. No download is available here.

[Security and privacy](SECURITY.md)
