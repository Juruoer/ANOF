import { createApp, h } from 'vue';
import AdminViewComponent from './AdminView.vue';
import { AdminStore } from './store.ts';
import type { AdminApi } from './api.ts';
export class AdminView {
    readonly root = document.createElement('div');
    readonly store: AdminStore;
    #app;
    constructor(api: AdminApi) { this.store = new AdminStore(api); this.#app = createApp({ setup: () => () => h(AdminViewComponent, { store: this.store }) }); this.#app.mount(this.root); void this.store.go({ kind: 'users' }); }
    destroy() { this.#app.unmount(); this.store.destroy(); }
}
