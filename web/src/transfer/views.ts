import { createApp, h } from 'vue';
import TransferViewComponent from './TransferView.vue';
import { DriveApi } from '../drive/api.ts';
import type { ApiClient } from '../api/client.ts';
import type { CurrentUser } from '../auth/protocol.ts';
import type { TransferStore } from './store.ts';
export class TransferView {
    readonly root = document.createElement('div');
    #app;
    constructor(client: ApiClient, user: CurrentUser, store: TransferStore, uploadPage = false) { const drive = new DriveApi(client, user); this.#app = createApp({ setup: () => () => h(TransferViewComponent, { store, drive, uploadPage }) }); this.#app.mount(this.root); }
    destroy() { this.#app.unmount(); }
}
