// Test-only IndexedDB surface used by the Node interoperability tests.
// Clone keys on both sides of the transaction, as a browser would.
export function useTestStorage() {
  const values = new Map()
  globalThis.indexedDB = {
    open() {
      const req = {}
      queueMicrotask(()=>{
        req.result = {
          close() {}, createObjectStore() {},
          transaction() {
            let aborted = false, commit = ()=>{}
            const store = {
              get(key) {
                const query = {}
                queueMicrotask(()=>{
                  query.result = structuredClone(values.get(key))
                  query.onsuccess()
                  if (aborted) return tx.onabort()
                  commit()
                  tx.oncomplete()
                })
                return query
              },
              put(value,key) {
                const copy = structuredClone(value)
                commit = ()=>values.set(key,copy)
              },
              delete(key) { commit = ()=>values.delete(key) }
            }
            const tx = {objectStore:()=>store,abort(){ aborted = true }}
            return tx
          }
        }
        req.onupgradeneeded?.()
        req.onsuccess()
      })
      return req
    }
  }
  return values
}
