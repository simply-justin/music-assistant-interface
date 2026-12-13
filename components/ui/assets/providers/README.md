# Provider logos

SVG assets from Music Assistant server tag `2.10.16`, each provider's `icon.svg`:
https://github.com/music-assistant/server/tree/2.10.16/music_assistant/providers

Upstream code/assets are distributed under Apache-2.0; service names and logos remain their respective owners’ trademarks. These identify configured music sources, not endorsement.

Run `python components/ui/tools/gen_provider_logos.py` with CairoSVG and Pillow installed to regenerate `provider_logos.hpp`. The firmware bundles the 20px images and needs no image download or SVG renderer for badges.
