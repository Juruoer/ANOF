import { createApp, h } from 'vue';
import UploadForm from './UploadForm.vue';
import { dialog } from '../components/dialog.ts';
import type { DriveApi } from '../drive/api.ts';
import type { Node } from '../drive/protocol.ts';
import type { TransferStore } from './store.ts';
import type { Upload } from './protocol.ts';
export function uploadDialog(host: HTMLElement, drive: DriveApi, store: TransferStore, fixed?: Node, repeat?: Upload) {
    const body = document.createElement('div');
    const app = createApp({ setup: () => () => h(UploadForm, { drive, store, ...(fixed ? { fixed } : {}), ...(repeat ? { repeat } : {}), onDone: () => modal.close(), onCancel: () => modal.close() }) });
    app.mount(body);
    const modal = dialog(host, repeat ? '重新上传' : '上传文件', body, () => app.unmount());
    return modal;
}
