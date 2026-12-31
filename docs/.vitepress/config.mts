import { existsSync, readFileSync, readdirSync } from 'node:fs'
import { fileURLToPath } from 'node:url'
import { defineConfig } from 'vitepress'
import type { DefaultTheme } from 'vitepress'
import GithubSlugger from 'github-slugger'

// Site: https://seeed-studio.github.io/reSpeaker_Clip/ (GitHub project page).
const repo = 'https://github.com/Seeed-Studio/reSpeaker_Clip'
const editBranch = 'main'
const origin = 'https://seeed-studio.github.io'
const siteUrl = `${origin}/reSpeaker_Clip/`
const siteTitle = 'reSpeaker Clip'
const siteDescription =
  'Documentation for the reSpeaker Clip, an open wearable AI recorder: the SenseCraft Voice ' +
  'app, Python and mobile SDKs, the AT command protocol and the Zephyr firmware.'

// --- versioned documentation -------------------------------------------------
// The site at the root documents the firmware in the repository today. Every
// release from 1.0.0 on additionally gets a frozen copy under /v<version>/:
// docs/scripts/build-snapshots.sh extracts docs/ as it was at the tag and runs
// this same configuration on it. Variables that tell a build which copy it is:
//
//   SITE_BASE      base path of this build
//   DOCS_SNAPSHOT  the version being archived ("1.0.0"); empty for the current site
//   SITE_VERSIONS  the archived versions, newest first (space separated)
//
// Without SITE_VERSIONS the current site reads the list written by the last
// run of build-snapshots.sh (docs/.vitepress/cache/snapshots-built.txt).
const here = fileURLToPath(new URL('.', import.meta.url))
const srcRoot = fileURLToPath(new URL('..', import.meta.url))
const siteBase = process.env.SITE_BASE ?? '/reSpeaker_Clip/'
const snapshot = process.env.DOCS_SNAPSHOT ?? ''
const builtList = `${here}cache/snapshots-built.txt`
const archived = (
  process.env.SITE_VERSIONS ??
  (existsSync(builtList) ? readFileSync(builtList, 'utf8').replace(/\n/g, ' ') : '')
)
  .split(/\s+/)
  .filter((s) => /^\d+\.\d+\.\d+$/.test(s))

// The firmware version of the tree this site is built from.
function treeVersion(): string {
  const f = `${srcRoot}../applications/clip/VERSION`
  if (!existsSync(f)) return ''
  const text = readFileSync(f, 'utf8')
  const get = (k: string) => text.match(new RegExp(`^${k} = (\\d+)$`, 'm'))?.[1]
  const v = ['VERSION_MAJOR', 'VERSION_MINOR', 'PATCHLEVEL'].map(get)
  return v.every(Boolean) ? v.join('.') : ''
}
const current = snapshot || treeVersion()

// The notice across the top of an archived copy (theme/ArchiveBanner.vue).
type ThemeConfig = DefaultTheme.Config & { banner?: { version: string; currentUrl: string } }

type Item = { text: string; link?: string; items?: Item[]; activeMatch?: string; collapsed?: boolean }

// One entry per docs/release_notes/vX.Y.Z.md, newest version first.
const notesDir = `${srcRoot}release_notes`
const versions: Item[] = existsSync(notesDir)
  ? readdirSync(notesDir)
      .filter((f) => /^v\d+\.\d+\.\d+\.md$/.test(f))
      .map((f) => f.slice(0, -3))
      .sort((a, b) => {
        const pa = a.slice(1).split('.').map(Number)
        const pb = b.slice(1).split('.').map(Number)
        return (pb[0] - pa[0]) || (pb[1] - pa[1]) || (pb[2] - pa[2])
      })
      .map<Item>((v) => ({ text: v, link: `/release_notes/${v}` }))
  : []

// Version switcher. The archived copies are separate builds, so their links
// are absolute and leave the single-page application.
//
// The current site is the release that matches the tree if there are notes for
// it, and otherwise the unreleased next version (the pages follow the code).
// Its own version is not listed twice while the two are the same.
const released = versions.some((v) => v.text === `v${current}`)
const currentEntry: Item =
  snapshot || !current
    ? { text: 'Current documentation', link: siteUrl }
    : released
      ? { text: `v${current} — latest`, link: siteUrl }
      : { text: `Latest (${current} in development)`, link: siteUrl }
const versionMenu: Item = {
  text: snapshot ? `v${snapshot}` : current ? (released ? `v${current}` : 'Latest') : 'Versions',
  items: [
    currentEntry,
    ...archived
      .filter((v) => v !== current)
      .map((v) => ({ text: `v${v}`, link: `${siteUrl}v${v}/` })),
  ],
}

const developers: Item[] = [
  { text: 'Overview', link: '/developers/' },
  { text: 'Python SDK', link: '/developers/python-sdk' },
  { text: 'Python library and tools', link: '/developers/python-lib' },
  { text: 'Mobile SDK', link: '/developers/mobile-sdk' },
  { text: 'Custom OLED content', link: '/developers/oled' },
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
  {
    text: 'Architecture',
    link: '/firmware/architecture/',
    collapsed: false,
    items: [
      { text: 'Modules', link: '/firmware/architecture/modules' },
      { text: 'Data Flow and State Machines', link: '/firmware/architecture/data-and-states' },
      { text: 'Threads and Memory', link: '/firmware/architecture/threads-and-memory' },
      { text: 'Hardware and Configuration', link: '/firmware/architecture/hardware-and-config' },
    ],
  },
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
    ],
  },
]

const releases: Item[] = [
  { text: 'Release Process', link: '/firmware/release' },
  { text: 'Versions', collapsed: false, items: versions },
]

const sections: Item[] = [
  { text: 'Product', items: product, activeMatch: '^/product/' },
  { text: 'App', items: app, activeMatch: '^/app/' },
  { text: 'Guide', items: guide, activeMatch: '^/guide/' },
  { text: 'Developers', items: developers, activeMatch: '^/developers/' },
  { text: 'Protocol', items: protocol, activeMatch: '^/protocol/' },
  { text: 'Firmware', items: firmware, activeMatch: '^/firmware/' },
  { text: 'Releases', link: '/release_notes/', activeMatch: '^/(release_notes|firmware/release)' },
]

export default defineConfig<ThemeConfig>({
  lang: 'en-US',
  title: snapshot ? `${siteTitle} ${snapshot}` : siteTitle,
  description: siteDescription,

  base: siteBase,
  cleanUrls: true,

  // Every page of an archived copy leaves room for its banner: the layout
  // reserves --vp-layout-top-height (theme/custom.css).
  transformPageData(pageData) {
    const fm = pageData.frontmatter
    if (snapshot) {
      fm.pageClass = ['has-banner', fm.pageClass].filter(Boolean).join(' ')
      fm.head ??= []
      fm.head.push(['meta', { name: 'robots', content: 'noindex' }])
    }
    // What a shared link shows (WeChat, Slack, X, ...): the page's own title and
    // description — every page has one in its frontmatter — and the product
    // picture (scripts/gen_og_image.py).
    const description = fm.description || siteDescription
    const heading = String(pageData.title || siteTitle)
    const title = heading.includes(siteTitle) ? heading : `${heading} · ${siteTitle}`
    const image = `${origin}${siteBase}images/og-image.jpg`
    const page = fm.layout === 'home'
      ? ''
      : pageData.relativePath.replace(/(^|\/)index\.md$/, '$1').replace(/\.md$/, '')
    fm.head ??= []
    fm.head.push(
      ['meta', { property: 'og:type', content: 'website' }],
      ['meta', { property: 'og:site_name', content: siteTitle }],
      ['meta', { property: 'og:title', content: title }],
      ['meta', { property: 'og:description', content: description }],
      ['meta', { property: 'og:url', content: `${origin}${siteBase}${page}` }],
      ['meta', { property: 'og:image', content: image }],
      ['meta', { property: 'og:image:width', content: '1200' }],
      ['meta', { property: 'og:image:height', content: '630' }],
      ['meta', { name: 'twitter:card', content: 'summary_large_image' }],
      ['meta', { name: 'twitter:title', content: title }],
      ['meta', { name: 'twitter:description', content: description }],
      ['meta', { name: 'twitter:image', content: image }],
    )
  },
  // The archived copies are extracted without their git history, and their
  // pages link to files of the repository that are not part of the site.
  lastUpdated: snapshot === '',
  ignoreDeadLinks: snapshot !== '',

  // docs/README.md is the documentation map for people browsing the repo on
  // GitHub; the site has its own landing page (index.md). The development log
  // is a record for the maintainers, not product documentation: it stays in
  // the repository and is not published.
  srcExclude: ['README.md', 'firmware/development-log.md'],

  // VitePress resolves each page path against the hostname with `new URL(path,
  // hostname)`, which drops any path the hostname carries — so the base path is
  // prefixed to every entry here. Archived copies get no sitemap, and are not
  // indexed.
  sitemap: snapshot === ''
    ? {
        hostname: origin,
        transformItems: (items) => items.map((i) => ({ ...i, url: siteBase + i.url.replace(/^\//, '') })),
      }
    : undefined,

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

  head: [['link', { rel: 'icon', type: 'image/png', href: `${siteBase}images/favicon.png` }]],

  themeConfig: {
    banner: snapshot ? { version: snapshot, currentUrl: siteUrl } : undefined,

    nav: [versionMenu, ...sections, { text: 'GitHub', link: repo }],

    sidebar: {
      '/product/': product,
      '/app/': app,
      '/guide/': guide,
      '/developers/': developers,
      '/protocol/': protocol,
      '/firmware/': firmware,
      '/release_notes/': releases,
    },

    // Three letters is enough (USB, OTA, RTC, BLE); the detailed view shows the
    // lines a result was found in.
    search: { provider: 'local', options: { detailedView: true, minSearchLength: 3 } },
    outline: { level: [2, 3], label: 'On this page' },

    socialLinks: [{ icon: 'github', link: repo }],
    editLink: snapshot
      ? undefined
      : {
          pattern: `${repo}/edit/${editBranch}/docs/:path`,
          text: 'Edit this page on GitHub',
        },

    footer: {
      message:
        'Released under the Apache 2.0 License. · ' +
        '<a href="https://www.seeedstudio.com/respeaker-clip-wearable-ai-recorder.html">Buy</a> · ' +
        '<a href="https://wiki.seeedstudio.com/respeaker_clip_getting_started/">Seeed Wiki</a> · ' +
        '<a href="https://forum.seeedstudio.com/">Forum</a>',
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
