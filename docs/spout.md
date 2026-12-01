# Spout Capture

**English** | [한국어](spout.ko.md)

Spout Capture (NSuite) is a source that shows video another app sends over [Spout](https://spout.zeal.co).
Spout shares video between apps on the same PC through the GPU, without a capture card or window capture.
Many visual and VJ apps send it, for example TouchDesigner and Resolume.

## Adding the source

1. Start the app that sends video and turn on its Spout output.
2. In OBS, click **+** under **Sources** and choose **Spout Capture (NSuite)**.
3. Choose the sender in **Sender** and click **OK**.

The source takes the sender's size. If the sender changes its size, the source follows.

## Settings

| Setting                         | Description |
| ------------------------------- | ----------- |
| Sender                          | The Spout sender to show. **Active sender** follows Spout's active sender (the one selected in SpoutSettings or SpoutPanel) and stays with it until it stops. A sender that is not running at the moment is listed as "(not running)" and is shown as soon as it starts. |
| Refresh senders                 | Updates the **Sender** list and the status line with the senders running now. If the source could not open the sender, it also tries again right away. |
| Sender uses premultiplied alpha | Turn on if the sender outputs premultiplied alpha. Signs that it does: semi-transparent parts look too dark, or soft edges have dark fringes. |

The line at the bottom shows what the source is doing: which sender it receives (with size and texture format), which sender it is waiting for, or why it cannot show the sender.

## When the sender stops

The source shows nothing while its sender is not running and takes no space in the scene.
When a sender with the same name starts again, the source shows it again by itself.
With **Active sender**, the source moves on to Spout's active sender at that moment.

The source receives frames only while it is visible in a scene, preview or projector.

## Limits

- **Same GPU only.** The sender must run on the same graphics card as OBS.
  On a laptop with two GPUs, set both apps to the same GPU in Windows **Settings > System > Display > Graphics**.
  Otherwise the status line says the sender's texture cannot be opened.
  The source keeps trying, at first every second and then every 10 seconds, so it recovers by itself once the cause is gone.
- **GPU sharing only.** Senders that share through CPU memory (Spout's memory share mode) are not supported.
- **SDR only.** Float textures (16- or 32-bit) are read as SDR values, the same way as 8-bit ones. HDR content is not supported.
- Supported texture formats: BGRA8, BGRX8, RGBA8, RGB10A2, RGBA16, RGBA16F, RGBA32F. Other formats are not supported.
