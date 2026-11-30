# Writing a Hype presentation

A presentation is one Markdown file. Edit it with any text tool, then use
`hype check`, `hype render`, and `hype export` to verify and ship it. If the
file is open in the Hype editor, saved edits appear there as long as the editor
has no unsaved changes of its own.

## Layout on disk

```text
my-talk/
  presentation.md
  images/      photos, diagrams, animated GIF/WebP, SVG
  videos/      mp4, m4v, mov, webm, mkv
```

Media is referenced by filename only: `![](city.jpg)` reads `images/city.jpg`
and `![](demo.mp4)` reads `videos/demo.mp4`.

## Front matter

```markdown
---
title: "My talk"
theme: tokyo-night
font: "JetBrains Mono"
---
```

`hype new` writes this for you, along with the theme's `color_*` values.
`hype themes` lists the installed themes, and `hype theme show <name> --json`
inspects a theme's full configuration. Any `color_*` value can be overridden
with a `#rrggbb` color: `color_background`, `color_foreground`, `color_accent`,
`color_green`, `color_red`, `color_yellow`, `color_magenta`, `color_cyan`,
`color_dark_foreground`, `color_accent_bar`.

## Theme Studio, Slide Backgrounds & Heading Emphasis

In Hype+, themes (`colors.toml`) and presentation front matter support:

1. **9 Semantic Color Roles:**
   - `background`: Slide background fill
   - `foreground`: Body text, bullet lists & table cells
   - `accent`: `# H1` titles, `**bold**` text & code functions
   - `cyan`: `## H2–H6` subheadings & code operators/symbols
   - `magenta`: Code keywords
   - `yellow`: Code types & classes
   - `green`: Code string literals & regexes
   - `red`: Numbers & variables
   - `dark_foreground`: Code comments & muted captions
2. **Automatic Slide Backgrounds (`first_slide_background`, `middle_slides_background`, `last_slide_background`):**
   - Place automatic logos, banners, watermarks, or header/footer text on Slide 1 (`first_slide_background`), Slides 2 through N-1 (`middle_slides_background`), and the final slide (`last_slide_background`).
   - Image placement syntax: `![position=top size=20%](logos.png)`
   - Text placement syntax: `[position=bottom-left size=20px] Course Footer`
   - Combine multiple items on the same slide role with `|`, for example:
     `![position=top size=20%](logos.png) | ![position=top-left size=6%](orange-bar.png)`
   - Use `"none"` to clear a default background.
3. **Heading Emphasis Bar (`heading_emphasis` & `accent_bar`):**
   - Comma-separated heading prefixes (e.g. `heading_emphasis = "### PART, ### SUPPLEMENT"`) automatically draw a colored emphasis bar (`accent_bar = "#e89005"`) above matching headings. Set `heading_emphasis = "none"` to disable.
4. **Diagram Bottom Captions (`lecture` theme):**
   - On `![fit](diagram.png)` slides with a top heading, any Markdown paragraph or bullet written *below* `![fit](diagram.png)` renders in a dedicated caption band below the figure.

## Slides

Separate slides with a line holding only `---`, with a blank line on either
side. Slides are 16:9 and text is sized to fit, so say less per slide: a
headline, a few bullets, or one short quote. `hype check` warns when a slide
holds so much that its text shrinks below a readable size.

````markdown
# A big idea

---

# Keep it simple

- Write in Markdown
- Tell your story

---

> Make something wonderful.

---

```ruby
puts "Code is highlighted when you name the language"
```
````

- `# Headline` is big. Lists, quotes, tables, and inline `code` work.
- `*asterisks*` are italic, `**double**` is bold, `_underscores_` underline.
- Ordinary line breaks stay visible on the slide.
- Tables use `| pipes |`; `:---:` centers a column and `---:` aligns it right.
  More than one space beside a cell's text pads it.
- `<!-- comments -->` are hidden from the slide; use them for speaker notes.
- A `---` inside a code fence does not split the slide.

## Images and video

Each slide takes one image or video. Options go inside the brackets:

| Markdown | Result |
| --- | --- |
| `![](diagram.png)` | Show the whole image |
| `![span](photo.jpg)` | Fill the slide, cropping as needed |
| `![fit](photo.jpg)` | Show the whole image, with any text overlaid |
| `![fit background=#ffffff](diagram.png)` | Fill the space around it with a color |
| `![fit background=blur](portrait.jpg)` | Fill it with a blurred copy of the image |
| `![fit background=auto](portrait.jpg)` | Match the image's edge color |
| `![overlay=0.5](photo.jpg)` | Darken the picture behind text, from 0 to 1 |
| `![loop muted](demo.mp4)` | Loop a video without sound |
| `![autoplay=false](demo.mp4)` | Wait for Space to play the video |
| `![poster=still.png](demo.mp4)` | Show an image from `images/` until it plays |
| `![position=bottom-right size=10%](logo.png)` | Place a small image, such as a logo, in a corner |

An `svg` code block draws SVG in the image's place, sharp at any size. Give it
a `viewBox`. `var(--accent)`, `var(--foreground)`, `var(--background)`,
`var(--dark-foreground)`, `var(--red)`, `var(--green)`, `var(--yellow)`,
`var(--magenta)`, and `var(--cyan)` are the theme's colors. Shapes and text
without a color take the theme's text color, and text takes the font.

````markdown
```svg
<svg viewBox="0 0 300 120">
  <rect x="120" y="20" width="60" height="100" fill="var(--accent)"/>
</svg>
```
````

Text on an image slide is overlaid in white over a slightly darkened picture.
An image with a headline spans the slide unless you say `fit`.

A placed image leaves the slide's text and theme colors alone. `position` is
`top-left`, `top`, `top-right`, `left`, `center`, `right`, `bottom-left`,
`bottom`, or `bottom-right`; `size` is the share of the slide it may fill, from
1% to 100% (default 10%). Placement is for images only and cannot be combined
with `fit`, `span`, `background`, or `overlay`.

## Commands & Built-in MCP Server

```text
hype new talk/presentation.md --title "My talk" --theme tokyo-night
hype check talk/presentation.md --json     every problem, with slide and line
hype slides talk/presentation.md --json    an outline of the slides
hype render talk/presentation.md --slide 3 -o slide.png
hype render talk/presentation.md -o slides/        every slide, plus slides.json
hype export talk/presentation.md talk.pdf          or talk.pptx
hype theme show lecture --json                     inspect theme colors & backgrounds
hype theme save my-theme --from lecture --accent "#0067a5" --middle-bg "[position=bottom-left size=20px] My Talk" --json
hype mcp                                           run the built-in MCP server over stdio
hype mcp --tools --json                            list all MCP tools and JSON schemas
```

Commands need no display. They exit 0 on success and 1 on failure, with errors
on stderr. Render a slide and look at the PNG to judge how it reads.
