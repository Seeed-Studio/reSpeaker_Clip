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

const guide: Item[] = [
  { text: 'Getting Started', link: '/getting-started' },
  { text: 'Firmware Upgrade', link: '/usb_dfu' },
  { text: 'Custom App Guide', link: '/custom_app_guide' },
  { text: 'Power Management', link: '/power' },
  { text: 'Troubleshooting', link: '/troubleshooting' },
]

const protocol: Item[] = [
  { text: 'AT Command Protocol', link: '/protocol' },
  { text: 'AT 协议规范（中文）', link: '/protocol.zh-CN' },
  { text: 'UDP File Transfer Protocol', link: '/udp_protocol' },
]

const reference: Item[] = [
  { text: 'System Architecture', link: '/architecture' },
  { text: 'Product Requirements', link: '/requirements' },
  { text: 'Audio Quality Standard', link: '/audio_quality_standard' },
  { text: 'Development Log', link: '/development' },
]

const releases = [
  { text: 'Release Process', link: '/release_process' },
  { text: 'Versions', collapsed: false, items: versions },
]

export default defineConfig({
  lang: 'en-US',
  title: 'reSpeaker Clip',
  description:
    'Documentation for the reSpeaker Clip firmware: AT command protocol, UDP file transfer, ' +
    'build, flashing and firmware upgrade.',

  // GitHub project page: https://<owner>.github.io/<repo>/
  base: '/reSpeaker_Clip/',
  cleanUrls: true,
  lastUpdated: true,

  // docs/README.md is the documentation map for people browsing the repo on
  // GitHub; the site has its own landing page (index.md).
  srcExclude: ['README.md'],

  sitemap: { hostname: 'https://seeed-studio.github.io' },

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
      { text: 'Guide', link: '/getting-started', activeMatch: '^/(getting-started|usb_dfu|custom_app_guide|power|troubleshooting)' },
      { text: 'Protocol', link: '/protocol', activeMatch: '^/(protocol|udp_protocol)' },
      { text: 'Reference', link: '/architecture', activeMatch: '^/(architecture|requirements|audio_quality_standard|development)' },
      { text: 'Releases', link: '/release_notes/', activeMatch: '^/(release_notes|release_process)' },
    ],

    sidebar: {
      '/getting-started': guide,
      '/usb_dfu': guide,
      '/custom_app_guide': guide,
      '/power': guide,
      '/troubleshooting': guide,
      '/protocol': protocol,
      '/udp_protocol': protocol,
      '/architecture': reference,
      '/requirements': reference,
      '/audio_quality_standard': reference,
      '/development': reference,
      '/release_notes': releases,
      '/release_process': releases,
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
