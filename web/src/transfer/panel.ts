import { createApp, h, shallowRef, ref } from 'vue';
import TransferPanel from './TransferPanel.vue';
import type { TransferStore } from './store.ts';
export function mountTransferPanel(host: HTMLElement) { const store = shallowRef<TransferStore | null>(null), gated = ref(true); const app = createApp({ setup: () => () => h(TransferPanel, { store: store.value, gated: gated.value }) }); app.mount(host); return { bind(next: TransferStore | null, blocked: boolean) { store.value = next; gated.value = blocked; }, destroy() { app.unmount(); } }; }
