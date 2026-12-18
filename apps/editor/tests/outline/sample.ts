interface Shape {
  area(): number;
}

type Id = string;

enum Color { Red }

namespace Geometry {
  export function area(s: Shape): number { return s.area(); }
}

abstract class Base {
  abstract name(): string;
}

declare function external(x: number): void;
