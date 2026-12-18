<script setup lang="ts">
// Click any picture of a page to open it in a viewer that really zooms:
// the wheel, the buttons, a double-click or a pinch scale it, a drag or the
// scroll bars move it, the arrow keys go to the previous or next picture of
// the page. Every image inside the page text is picked up after each route
// change; an image that is itself a link, or that carries class="no-zoom",
// is left alone.
import { computed, nextTick, onBeforeUnmount, onMounted, ref, watch } from 'vue'
import { useRoute } from 'vitepress'

type Item = { el: HTMLImageElement; src: string; alt: string; caption: string; natural: number }

const MIN_SCALE = 0.15
const MAX_SCALE = 16

const route = useRoute()
const stage = ref<HTMLElement | null>(null)
const picture = ref<HTMLImageElement | null>(null)
const hint = ref<HTMLElement | null>(null)
const closeButton = ref<HTMLButtonElement | null>(null)

const items = ref<Item[]>([])
const index = ref(-1)
const scale = ref(1)      // picture width = base x scale
const base = ref(1)       // the width it opens at: its own pixels, or the stage's
const hinted = ref(false)
const hintStyle = ref({ left: '0px', top: '0px' })

const open = computed(() => index.value >= 0)
const current = computed(() => items.value[index.value] ?? null)
const width = computed(() => Math.round(base.value * scale.value))
const percent = computed(() => {
  const n = current.value?.natural
  return n ? Math.round((width.value / n) * 100) : Math.round(scale.value * 100)
})
const atFit = computed(() => Math.abs(scale.value - 1) < 0.004)
const pictureStyle = computed(() => ({ width: `${width.value}px`, maxWidth: 'none' }))

// An SVG without pixel dimensions reports the default object size (272 for a
// 960 x 530 drawing), so its real width is read from the viewBox instead.
const viewBoxWidths = new Map<string, Promise<number>>()

function svgWidth(src: string): Promise<number> {
  let pending = viewBoxWidths.get(src)
  if (!pending) {
    pending = fetch(src)
      .then((r) => (r.ok ? r.text() : ""))
      .then((text) => {
        const m = /viewBox="[\d.-]+ ([\d.-]+) ([\d.-]+)/.exec(text)
        return m ? parseFloat(m[2]) || 0 : 0
      })
      .catch(() => 0)
    viewBoxWidths.set(src, pending)
  }
  return pending
}

async function naturalWidthOf(el: HTMLImageElement): Promise<number> {
  if (/\.svg(\?|$)/.test(el.src)) {
    const w = await svgWidth(el.src)
    if (w) return w
  }
  return el.naturalWidth || 0
}

function collect(): Item[] {
  return Array.from(document.querySelectorAll<HTMLImageElement>('.vp-doc img.zoomable')).map((el) => {
    const figure = el.closest('figure')
    return {
      el,
      src: el.currentSrc || el.src,
      alt: el.alt || 'Picture',
      caption: figure?.querySelector('figcaption')?.textContent?.trim() ?? '',
      natural: 0,
    }
  })
}

function decorate() {
  hinted.value = false
  document.querySelectorAll<HTMLImageElement>('.vp-doc img').forEach((el) => {
    if (el.classList.contains('zoomable') || el.classList.contains('no-zoom') || el.closest('a')) return
    if (!el.getAttribute('src')) return
    el.classList.add('zoomable')
    el.setAttribute('tabindex', '0')
    el.setAttribute('role', 'button')
    el.setAttribute('aria-label', `Enlarge picture: ${el.alt || 'picture'}`)
    el.addEventListener('click', activate)
    el.addEventListener('keydown', keyOnPicture)
    el.addEventListener('pointerenter', enterPicture)
    el.addEventListener('pointerleave', hideHint)
  })
}

let trigger: HTMLElement | null = null

async function show(i: number) {
  if (!items.value.length) return
  index.value = (i + items.value.length) % items.value.length
  hideHint()
  const item = items.value[index.value]
  if (!item.natural) item.natural = await naturalWidthOf(item.el)
  await nextTick()
  fit()
}

function activate(event: Event) {
  const el = event.currentTarget as HTMLImageElement
  items.value = collect()
  if (index.value < 0) trigger = el
  void show(Math.max(0, items.value.findIndex((it) => it.el === el)))
}

function keyOnPicture(event: KeyboardEvent) {
  if (event.key !== 'Enter' && event.key !== ' ') return
  event.preventDefault()
  activate(event)
}

function close() {
  index.value = -1
  trigger?.focus({ preventScroll: true })
  trigger = null
}

function step(delta: number) {
  if (items.value.length > 1) void show(index.value + delta)
}

function fit() {
  const st = stage.value
  const cell = st?.firstElementChild
  const pad = cell ? parseFloat(getComputedStyle(cell).paddingLeft) * 2 : 48
  const room = (st?.clientWidth ?? 960) - pad
  base.value = Math.max(120, Math.min(room, current.value?.natural || room))
  scale.value = 1
  if (st) {
    st.scrollLeft = 0
    st.scrollTop = 0
  }
}

function setScale(next: number, cx?: number, cy?: number) {
  next = Math.min(MAX_SCALE, Math.max(MIN_SCALE, next))
  if (next === scale.value) return
  const st = stage.value
  const pic = picture.value
  if (!st || !pic || cx === undefined || cy === undefined) {
    scale.value = next
    return
  }
  // Keep the point of the picture that sits under (cx, cy) there.
  const before = pic.getBoundingClientRect()
  const rx = (cx - before.left) / before.width
  const ry = (cy - before.top) / before.height
  scale.value = next
  void nextTick(() => {
    const after = pic.getBoundingClientRect()
    st.scrollLeft += after.left + rx * after.width - cx
    st.scrollTop += after.top + ry * after.height - cy
  })
}

function zoomBy(factor: number) {
  const st = stage.value
  if (!st) return
  const r = st.getBoundingClientRect()
  setScale(scale.value * factor, r.left + r.clientWidth / 2, r.top + r.clientHeight / 2)
}

function actualSize() {
  const n = current.value?.natural
  if (n) setScale(n / base.value)
}

function onWheel(event: WheelEvent) {
  setScale(scale.value * (event.deltaY < 0 ? 1.15 : 1 / 1.15), event.clientX, event.clientY)
}

function onDoubleClick(event: MouseEvent) {
  if (closeTimer) {
    clearTimeout(closeTimer)
    closeTimer = null
  }
  setScale(scale.value > 1.01 ? 1 : 2.5, event.clientX, event.clientY)
}

// A click on the picture or on the backdrop closes the viewer. The first click
// of a double-click is held back for the double-click interval, so that the
// zoom still wins.
function onClick(event: MouseEvent) {
  if (event.detail !== 1 || !stillPress) return
  stillPress = false
  closeTimer = setTimeout(() => {
    closeTimer = null
    close()
  }, DOUBLE_CLICK_MS)
}

// --- drag to move, two fingers to pinch, a plain click closes ---------------
const pointers = new Map<number, { x: number; y: number }>()
let drag: { sx: number; sy: number; lx: number; ly: number } | null = null
let pinch: { d: number; scale: number } | null = null
let press: { x: number; y: number } | null = null
let stillPress = false    // the press has not turned into a drag or a pinch
let closeTimer: ReturnType<typeof setTimeout> | null = null
const CLICK_TOLERANCE = 6
const DOUBLE_CLICK_MS = 240

function onPointerDown(event: PointerEvent) {
  stage.value?.setPointerCapture(event.pointerId)
  pointers.set(event.pointerId, { x: event.clientX, y: event.clientY })
  const st = stage.value
  if (!st) return
  if (pointers.size === 1) {
    press = { x: event.clientX, y: event.clientY }
    stillPress = true
    drag = { sx: st.scrollLeft, sy: st.scrollTop, lx: event.clientX, ly: event.clientY }
    pinch = null
  } else if (pointers.size === 2) {
    stillPress = false
    const [a, b] = [...pointers.values()]
    pinch = { d: Math.hypot(a.x - b.x, a.y - b.y), scale: scale.value }
    drag = null
  }
}

function onPointerMove(event: PointerEvent) {
  if (!pointers.has(event.pointerId)) return
  pointers.set(event.pointerId, { x: event.clientX, y: event.clientY })
  if (press && Math.hypot(event.clientX - press.x, event.clientY - press.y) > CLICK_TOLERANCE) {
    stillPress = false
  }
  const st = stage.value
  if (!st) return
  if (pointers.size === 2 && pinch) {
    const [a, b] = [...pointers.values()]
    const d = Math.hypot(a.x - b.x, a.y - b.y)
    setScale(pinch.scale * (d / pinch.d), (a.x + b.x) / 2, (a.y + b.y) / 2)
  } else if (drag) {
    st.scrollLeft = drag.sx - (event.clientX - drag.lx)
    st.scrollTop = drag.sy - (event.clientY - drag.ly)
  }
}

function onPointerUp(event: PointerEvent) {
  pointers.delete(event.pointerId)
  if (pointers.size < 2) pinch = null
  const st = stage.value
  if (pointers.size === 1 && st) {
    const [p] = [...pointers.values()]
    drag = { sx: st.scrollLeft, sy: st.scrollTop, lx: p.x, ly: p.y }
  } else if (pointers.size === 0) {
    drag = null
  }
}

// --- keyboard, hint, lifecycle ---------------------------------------------
function onKey(event: KeyboardEvent) {
  if (!open.value) return
  if (event.key === 'Escape') close()
  else if (event.key === '+' || event.key === '=') zoomBy(1.25)
  else if (event.key === '-' || event.key === '_') zoomBy(1 / 1.25)
  else if (event.key === '0') fit()
  else if (event.key === '1') actualSize()
  else if (event.key === 'ArrowRight') step(1)
  else if (event.key === 'ArrowLeft') step(-1)
  else return
  event.preventDefault()
}

function enterPicture(event: Event) {
  const h = hint.value
  const el = event.currentTarget as HTMLElement
  if (!h) return
  const r = el.getBoundingClientRect()
  if (r.width < 120) return
  hintStyle.value = {
    left: `${Math.round(r.right - h.offsetWidth - 12)}px`,
    top: `${Math.round(r.bottom - h.offsetHeight - 12)}px`,
  }
  hinted.value = true
}

function hideHint() {
  hinted.value = false
}

watch(open, async (value) => {
  document.body.classList.toggle('img-viewer-open', value)
  if (value) {
    await nextTick()
    closeButton.value?.focus({ preventScroll: true })
  }
})

// The path changes once the next page's component has loaded; the pictures
// of that page are in the document a tick later.
watch(() => route.path, async () => {
  if (open.value) close()
  await nextTick()
  decorate()
})

onMounted(() => {
  decorate()
  window.addEventListener('keydown', onKey)
  window.addEventListener('scroll', hideHint, true)
  window.addEventListener('resize', hideHint)
})

onBeforeUnmount(() => {
  window.removeEventListener('keydown', onKey)
  window.removeEventListener('scroll', hideHint, true)
  window.removeEventListener('resize', hideHint)
  document.body.classList.remove('img-viewer-open')
})
</script>

<template>
  <span v-show="hinted" ref="hint" class="zoom-hint" :style="hintStyle" aria-hidden="true">
    Click to zoom
  </span>

  <Teleport to="body">
    <div
      v-if="open"
      class="img-viewer"
      role="dialog"
      aria-modal="true"
      :aria-label="current?.caption || current?.alt"
    >
      <header class="img-viewer__bar">
        <p class="img-viewer__title">
          <span class="img-viewer__caption">{{ current?.caption || current?.alt }}</span>
          <span v-if="items.length > 1" class="img-viewer__count">{{ index + 1 }} / {{ items.length }}</span>
        </p>
        <div class="img-viewer__actions">
          <button type="button" title="Zoom out (-)" aria-label="Zoom out" @click="zoomBy(1 / 1.25)">
            &minus;
          </button>
          <button
            type="button"
            class="img-viewer__percent"
            :class="{ 'is-fit': atFit }"
            title="Fit to the window (0)"
            aria-label="Fit to the window"
            @click="fit"
          >
            {{ percent }}%
          </button>
          <button type="button" title="Zoom in (+)" aria-label="Zoom in" @click="zoomBy(1.25)">
            +
          </button>
          <button type="button" title="One image pixel per screen pixel (1)" @click="actualSize">
            1:1
          </button>
          <a :href="current?.src" target="_blank" rel="noopener" title="Open the picture file in a new tab">
            Open
          </a>
          <button ref="closeButton" type="button" title="Close (Esc, or click the picture)" @click="close">
            Close
          </button>
        </div>
      </header>

      <div
        ref="stage"
        class="img-viewer__stage"
        @wheel.prevent="onWheel"
        @pointerdown="onPointerDown"
        @pointermove="onPointerMove"
        @pointerup="onPointerUp"
        @pointercancel="onPointerUp"
        @click="onClick"
        @dblclick="onDoubleClick"
      >
        <div class="img-viewer__cell">
          <img
            ref="picture"
            :src="current?.src"
            :alt="current?.alt"
            :style="pictureStyle"
            draggable="false"
          >
        </div>
      </div>

      <button
        v-if="items.length > 1"
        type="button"
        class="img-viewer__nav is-prev"
        title="Previous picture"
        aria-label="Previous picture"
        @click="step(-1)"
      >
        &lsaquo;
      </button>
      <button
        v-if="items.length > 1"
        type="button"
        class="img-viewer__nav is-next"
        title="Next picture"
        aria-label="Next picture"
        @click="step(1)"
      >
        &rsaquo;
      </button>
    </div>
  </Teleport>
</template>
