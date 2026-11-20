import { createApp, h, shallowRef } from 'vue';
import DestinationPickerView from './DestinationPicker.vue';
import { describeFailure } from '../api/errors.ts';
import type { DriveApi } from './api.ts';
import type { Node, Space } from './protocol.ts';

export type PickerState = {kind:'spaces'} | {kind:'loading'} | {kind:'error'; message:string} |
  {kind:'directory'; parent:Node; ancestors:Node[]; children:Node[]; cursor:string|undefined; next:string|null};

// Read cancellation only releases this view; it never implies a file transaction rollback.
export class DestinationPicker {
  readonly root = document.createElement('div');
  #api: DriveApi;
  #spaces: Space[];
  #select: (node: Node | null) => void;
  #epoch = 0;
  #controller = new AbortController();
  #state = shallowRef<PickerState>({kind:'spaces'});
  #app;
  constructor(api: DriveApi, spaces: Space[], selected: (node: Node | null) => void) {
    this.#api = api; this.#spaces = spaces; this.#select = selected;
    this.#app=createApp({setup:()=>()=>h(DestinationPickerView,{state:this.#state.value,spaces:this.#spaces,onOpen:(id:string,cursor?:string)=>{void this.open(id,cursor);},onSpaces:()=>this.showSpaces()})});
    this.#app.mount(this.root); this.#select(null);
  }
  destroy(): void { this.#epoch++; this.#controller.abort(); this.#select(null); this.#app.unmount(); }
  showSpaces(): void {
    this.#epoch++; this.#controller.abort(); this.#select(null); this.#state.value={kind:'spaces'};
  }
  async open(id: string, cursor?: string): Promise<void> {
    const epoch = ++this.#epoch;
    this.#controller.abort(); this.#controller = new AbortController(); this.#select(null);
    this.#state.value={kind:'loading'};
    try {
      const parent = await this.#api.node(id, this.#controller.signal);
      if (parent.kind !== 'directory' || !this.#spaces.some(s => s.id === parent.space_id)) throw Error('目标目录无效。');
      const page = await this.#api.children(parent, cursor, this.#controller.signal);
      const ancestors: Node[] = [parent], seen = new Set([parent.id]);
      while (ancestors[0]!.parent_id) {
        const id = ancestors[0]!.parent_id!;
        if (seen.has(id) || ancestors.length >= 128) throw Error('目标目录路径无效。');
        seen.add(id);
        const ancestor = await this.#api.node(id, this.#controller.signal);
        if (ancestor.space_id !== parent.space_id || ancestor.kind !== 'directory') throw Error('目标目录路径无效。');
        ancestors.unshift(ancestor);
      }
      if (!this.#spaces.some(space => space.id === parent.space_id && space.root_node_id === ancestors[0]!.id)) throw Error('目标目录路径无效。');
      if (epoch !== this.#epoch) return;
      this.#state.value={kind:'directory',parent,ancestors,children:page.items.filter(item=>item.kind==='directory'),cursor,next:page.next_cursor};
      this.#select(parent);
    } catch (error) {
      if (epoch !== this.#epoch) return;
      this.#state.value={kind:'error',message:describeFailure(error)};
    }
  }
}
