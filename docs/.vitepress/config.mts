import { readdirSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { defineConfig } from 'vitepress'
import GithubSlugger from 'github-slugger'

// Site: https://seeed-studio.github.io/reSpeaker_Clip/ (GitHub project page).
const repo = 'https://github.com/Seeed-Studio/reSpeaker_Clip'
const editBranch = 'main'

type Item = { text: string; link: string }

// One entry per docs/release_notes/vX.Y.Z.md, newest version first.
const versions = readdirSync(fileURLToPath(new URL('../release_notes', import.meta.url)))
  .filter((f) => /^v\d+\.\d+\.\d+\.md$/.test(f))
  .map((f) => f.slice(0, -3))
  .sort((a, b) => {
    const pa = a.slice(1).split('.').map(Number)
    const pb = b.slice(1).split('.').map(Number)
    return (pb[0] - pa[0]) || (pb[1] - pa[1]) || (pb[2] - pa[2])
  })
  .map<Item>((v) => ({ text: v, link: `/release_notes/${v}` }))

const developers: Item[] = [
  { text: 'Overview', link: '/developers/' },
  { text: 'Python SDK', link: '/developers/python-sdk' },
  { text: 'Python library and tools', link: '/developers/python-lib' },
  { text: 'Mobile SDK', link: '/developers/mobile-sdk' },
  { text: 'RTC live streaming', link: '/developers/rtc-streaming' },
  { text: 'Tutorials', link: '/developers/tutorials' },
]

const protocol: Item[] = [
  { text: 'Overview', link: '/protocol/' },
  { text: 'AT Command Reference', link: '/protocol/at-commands' },
  { text: 'BLE File Transfer', link: '/protocol/ble-file-transfer' },
  { text: 'States, Events and the Button', link: '/protocol/events' },
  { text: 'UDP File Transfer', link: '/protocol/udp' },
  { text: 'BLE OTA for Client Developers', link: '/protocol/ble-ota' },
  { text: 'Protocol Notes', link: '/protocol/notes' },
]

const product: Item[] = [
  { text: 'Overview', link: '/product/overview' },
  { text: 'Hardware', link: '/product/hardware' },
  { text: 'Quick Start', link: '/product/quick-start' },
]

const app: Item[] = [
  { text: 'Getting started', link: '/app/' },
  { text: 'Connect a device', link: '/app/connect' },
  { text: 'Recordings and sync', link: '/app/recordings' },
  { text: 'AI: transcribe and summarize', link: '/app/ai' },
  { text: 'Device management', link: '/app/device' },
  { text: 'App FAQ', link: '/app/faq' },
]

const guide: Item[] = [
  { text: 'Buttons and display', link: '/guide/buttons-and-display' },
  { text: 'Recording', link: '/guide/recording' },
  { text: 'Wi-Fi', link: '/guide/wifi' },
  { text: 'USB', link: '/guide/usb' },
  { text: 'Firmware Upgrade', link: '/guide/firmware-update' },
  { text: 'Device FAQ', link: '/guide/faq' },
]

const firmware: Item[] = [
  { text: 'Overview', link: '/firmware/' },
  { text: 'Build and Flash', link: '/firmware/build' },
  { text: 'Architecture', link: '/firmware/architecture' },
  { text: 'Power Management', link: '/firmware/power' },
  {
    text: 'Extending',
    items: [
      { text: 'Add a Custom AT Command', link: '/firmware/extend-at' },
      { text: 'Custom App Guide', link: '/firmware/custom-app' },
    ],
  },
  { text: 'Testing', link: '/firmware/testing' },
  { text: 'Troubleshooting', link: '/firmware/troubleshooting' },
  {
    text: 'Reference',
    items: [
      { text: 'Release Process', link: '/firmware/release' },
      { text: 'Product Requirements', link: '/firmware/requirements' },
      { text: 'Audio Quality Standard', link: '/firmware/audio-quality-standard' },
      { text: 'Development Log', link: '/firmware/development-log' },
    ],
  },
]

const releases = [
  { text: 'Release Process', link: '/firmware/release' },
  { text: 'Versions', collapsed: false, items: versions },
]

export default defineConfig({
  lang: 'en-US',
  title: 'reSpeaker Clip',
  description:
    'Documentation for the reSpeaker Clip, an open wearable AI recorder: the SenseCraft Voice ' +
    'app, Python and mobile SDKs, the AT command protocol and the Zephyr firmware.',

  // GitHub project page: https://<owner>.github.io/<repo>/
  base: '/reSpeaker_Clip/',
  cleanUrls: true,
  lastUpdated: true,

  // docs/README.md is the documentation map for people browsing the repo on
  // GitHub; the site has its own landing page (index.md).
  srcExclude: ['README.md'],

  sitemap: { hostname: 'https://seeed-studio.github.io' },

  head: [['link', { rel: 'icon', type: 'image/png', href: '/images/favicon.png' }]],

  markdown: {
    // The docs carry GitHub-style in-page anchors (e.g. #atwsta---wifi-sta-join-a-router),
    // which must resolve to the same ids on the site.
    anchor: { slugify: (s: string) => new GithubSlugger().slug(s) },
    lineNumbers: false,
    config(md) {
      // No "kconfig" grammar in the highlighter: Kconfig snippets (key = y,
      // # comments) read well as ini.
      const fence = md.renderer.rules.fence!
      md.renderer.rules.fence = (tokens, idx, options, env, self) => {
        if (tokens[idx].info.trim() === 'kconfig') tokens[idx].info = 'ini'
        return fence(tokens, idx, options, env, self)
      }
    },
  },

  // The default theme with local search produces one ~600 kB chunk; that is
  // expected and not worth a warning on every build.
  vite: { build: { chunkSizeWarningLimit: 1200 } },

  themeConfig: {
    nav: [
      { text: 'Product', items: product, activeMatch: '^/product/' },
      { text: 'App', items: app, activeMatch: '^/app/' },
      { text: 'Guide', items: guide, activeMatch: '^/guide/' },
      { text: 'Developers', items: developers, activeMatch: '^/developers/' },
      { text: 'Protocol', items: protocol, activeMatch: '^/protocol/' },
      { text: 'Firmware', items: firmware, activeMatch: '^/firmware/' },
      { text: 'Releases', link: '/release_notes/', activeMatch: '^/(release_notes|firmware/release)' },
    ],

    sidebar: {
      '/product/': product,
      '/app/': app,
      '/guide/': guide,
      '/developers/': developers,
      '/protocol/': protocol,
      '/firmware/': firmware,
      '/release_notes/': releases,
    },

    search: { provider: 'local' },
    outline: { level: [2, 3], label: 'On this page' },

    socialLinks: [{ icon: 'github', link: repo }],
    editLink: {
      pattern: `${repo}/edit/${editBranch}/docs/:path`,
      text: 'Edit this page on GitHub',
    },

    footer: {
      message: 'Released under the Apache 2.0 License.',
      copyright: 'Copyright © 2026 Seeed Studio',
    },

    docFooter: { prev: 'Previous page', next: 'Next page' },
    lastUpdatedText: 'Last updated',
    darkModeSwitchLabel: 'Appearance',
    lightModeSwitchTitle: 'Switch to light theme',
    darkModeSwitchTitle: 'Switch to dark theme',
    sidebarMenuLabel: 'Menu',
    returnToTopLabel: 'Back to top',
    externalLinkIcon: true,
  },
})
