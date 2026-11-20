import { createApp, h } from 'vue';
import DriveViewComponent from './DriveView.vue';
import { DriveStore } from './store.ts';
import type { DriveApi } from './api.ts';
import { validateSearch } from './protocol.ts';
import type { Node } from './protocol.ts';
import { notify } from '../components/notifications.ts';
import { describeFailure } from '../api/errors.ts';
export class DriveView {
    readonly root = document.createElement('div');
    readonly store: DriveStore;
    readonly ready: Promise<void>;
    #app;
    constructor(api: DriveApi, upload: (node: Node) => void) { this.store = new DriveStore(api); this.#app = createApp({ setup: () => () => h(DriveViewComponent, { store: this.store, upload }) }); this.#app.mount(this.root); this.ready = this.store.go({ kind: 'spaces' }).then(() => this.openSpace('private', false, false)); }
    async openSpace(kind: 'private' | 'public', trash = false, wait = true): Promise<void> { if (wait)
        await this.ready; const space = this.store.spaces.find(s => s.kind === kind); if (space)
        await this.store.go(trash ? { kind: 'trash', space: space.id } : { kind: 'directory', space: space.id, node: space.root_node_id }); }
    async search(kind: 'private' | 'public', query: string): Promise<void> { await this.ready; try {
        const space = (await this.store.api.spaces()).find(s => s.kind === kind)!;
        await this.store.go({ kind: 'search', space: space.id, query: validateSearch(query) });
    }
    catch (error) {
        notify(describeFailure(error), 'error');
    } }
    destroy() { this.#app.unmount(); this.store.destroy(); }
}
