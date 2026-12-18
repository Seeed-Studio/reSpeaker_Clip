import { h } from 'vue'
import DefaultTheme from 'vitepress/theme'
import type { Theme } from 'vitepress'
import ArchiveBanner from './ArchiveBanner.vue'
import ImageViewer from './ImageViewer.vue'
import './custom.css'

export default {
  extends: DefaultTheme,
  Layout() {
    return h(DefaultTheme.Layout, null, {
      // Above the navigation bar: the notice of an archived copy of the site.
      'layout-top': () => h(ArchiveBanner),
      // After the page: the viewer that zooms every picture of the page.
      'layout-bottom': () => h(ImageViewer),
    })
  },
} satisfies Theme
