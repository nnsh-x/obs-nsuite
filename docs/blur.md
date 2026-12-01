# Redact Blur / Blur

**English** | [한국어](blur.ko.md)

obs-nsuite has two filters that blur regions of the screen.
Both are video filters you add to a source, and they have nearly the same settings.

| Filter               | Use                                                     |
| -------------------- | ------------------------------------------------------- |
| Redact Blur (NSuite) | Hiding **sensitive** information such as UIDs or personal details |
| Blur (NSuite)        | Ordinary blur                                           |

See "How it works" below for the difference between the two.

## Adding a filter

1. Right-click the source that shows the content to hide (for example, a game capture) and open **Filters**.
2. Click the **+** button at the bottom and choose **Redact Blur (NSuite)** or **Blur (NSuite)**.
3. Set the region's position and size (see "Region settings" below).
   If the region is hard to see, turn on **Show region outlines** to check where it is.

## Region settings

A filter can have up to 8 regions.
One "Region 1, 2, …" group appears for each region set in **Regions**.
Set the following for each region.

### Alignment and offset

Choose which side of the source the region attaches to, and how far from it the region sits.

- **Horizontal alignment:** ← Left / ↔ Center / → Right
- **Vertical alignment:** ↑ Top / ↕ Middle / ↓ Bottom
- **Horizontal offset, vertical offset:** The distance from the aligned edge.
  **Positive values move the region into the source.**
  - Left-aligned moves it right; right-aligned moves it left.
  - Top-aligned moves it down; bottom-aligned moves it up.
  - When centered, positive is right (horizontal) or down (vertical).

Example: to hide a UID in the bottom-right corner of the source, choose horizontal alignment **Right** and vertical alignment **Bottom**,
then enter how far it is from the corner as offsets (for example, horizontal 80, vertical 2).
The region's right edge is then 80 from the right edge of the source, and its bottom edge 2 from the bottom edge of the source.

### Width, height

The size of the region. Make it large enough to fully cover what you want to hide.

### Unit

- **Pixels (px):** Values are used as pixels. Easier when the source resolution does not change.
- **Percent (%):** Horizontal values (horizontal offset, width) are % of the source width; vertical values (vertical offset, height) are % of the source height. The region keeps the same relative position when the resolution changes.

Changing the unit converts the current values, so the region stays where it is.

## Appearance settings

These settings only change **how it looks**.

| Setting | Default | Description |
|---|---|---|
| **Ring thickness** (Redact Blur only) | 3 px | How many pixels outside the region supply the colors that fill the redacted region. If thin lines or noise show along the edges of the result, try increasing it. |
| **Blur radius** | 20 px | How far the blur reaches from each point. |
| **Feather** | 8 px | Width of the band around the region that blends smoothly into the original. Increase it if the edge looks hard. |
| **Show region outlines** | Off | Draws red outlines around the regions for positioning. **They also appear in the stream and recordings**, so turn this off before streaming or recording. |

Note: with Redact Blur, the region looks blurry even with a blur radius of 0.
That is because it discards the original content and smoothly repaints it from the surrounding colors.

## How it works

**Redact Blur:** Deletes the original content of the region and fills it with colors from the ring outside the region, whose width is set by ring thickness.
The redacted content is not in the output at all, so there is no way to recover the original text.
With several regions, all of them are deleted before anything is blurred, and the fill uses only colors outside every region, so regions that touch or overlap do not leak each other's content.

**Blur (ordinary):** The common approach of mixing the pixels in the region to blur them.
Content with a known format, such as a UID, may be recoverable under certain conditions.

## Performance

These filters only process the area around each region, so smaller regions cost less, regardless of the source resolution.

More regions cost more. On some systems, the cost can jump all at once at about 7–8 regions.
