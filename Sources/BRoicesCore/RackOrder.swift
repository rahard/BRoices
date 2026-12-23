/// Small helpers for reordering rack slots. Kept free of UI so they can be tested.
public enum RackOrder {
    /// Moves the element at `source` so that it ends up at `destination`.
    /// Returns the new index, or nil when the move is a no-op / invalid.
    @discardableResult
    public static func move<T>(_ items: inout [T], from source: Int, to destination: Int) -> Int? {
        guard items.indices.contains(source), items.indices.contains(destination),
              source != destination else { return nil }
        let item = items.remove(at: source)
        items.insert(item, at: destination)
        return destination
    }

    @discardableResult
    public static func moveUp<T>(_ items: inout [T], at index: Int) -> Int? {
        move(&items, from: index, to: index - 1)
    }

    @discardableResult
    public static func moveDown<T>(_ items: inout [T], at index: Int) -> Int? {
        move(&items, from: index, to: index + 1)
    }
}
