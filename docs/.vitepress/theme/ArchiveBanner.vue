<script setup lang="ts">
import { useData } from 'vitepress'

type Banner = { version: string; currentUrl: string }

// Set by .vitepress/config.mts for an archived copy of the site only; the
// current site renders nothing here.
const { theme } = useData()
const banner = (theme.value as { banner?: Banner }).banner
</script>

<template>
  <aside v-if="banner" class="archive-banner">
    <p class="long">
      You are reading the documentation of firmware <strong>v{{ banner.version }}</strong
      >, archived as it was at the release and no longer updated.
      <a :href="banner.currentUrl">Go to the current documentation</a>
    </p>
    <p class="short">
      Archived: firmware <strong>v{{ banner.version }}</strong>.
      <a :href="banner.currentUrl">Current docs</a>
    </p>
  </aside>
</template>

<style scoped>
/* The bar sits above the navigation. The page makes room for it through
   --vp-layout-top-height (custom.css, .Layout.has-banner). */
.archive-banner {
  position: fixed;
  top: 0;
  left: 0;
  z-index: var(--vp-z-index-layout-top);
  display: flex;
  align-items: center;
  justify-content: center;
  width: 100%;
  height: var(--vp-layout-top-height);
  padding: 0 16px;
  overflow: hidden;
  font-size: 13px;
  font-weight: 500;
  line-height: 1.4;
  text-align: center;
  color: #6a5416;
  background: #fff6d9;
  border-bottom: 1px solid #efdfa6;
}

.dark .archive-banner {
  color: #e6d6a0;
  background: #2c2409;
  border-bottom-color: #4d3f14;
}

.archive-banner p {
  margin: 0;
}

.archive-banner .short {
  display: none;
}

.archive-banner strong {
  font-weight: 600;
}

.archive-banner a {
  color: var(--vp-c-brand-1);
  font-weight: 600;
  text-decoration: underline;
  text-underline-offset: 3px;
}

@media (max-width: 640px) {
  .archive-banner .long {
    display: none;
  }

  .archive-banner .short {
    display: inline;
  }
}
</style>
