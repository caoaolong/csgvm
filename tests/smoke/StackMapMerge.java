interface S5eRoot {
    int id();
}

interface S5eSub extends S5eRoot {
}

class S5eA implements S5eRoot, S5eSub {
    public int id() {
        return 1;
    }
}

class S5eB implements S5eRoot, S5eSub {
    public int id() {
        return 2;
    }
}

abstract class S5eBase {
    abstract int value();

    int tag() {
        return value() + 100;
    }
}

class S5eCircle extends S5eBase {
    int value() {
        return 10;
    }
}

class S5eSquare extends S5eBase {
    int value() {
        return 20;
    }
}

public class StackMapMerge {
    static void boom(boolean fail) {
        if (fail) {
            throw new RuntimeException("boom");
        }
    }

    public static void main(String[] args) {
        boolean first = args.length == 0;

        // 1) 多接口极大特化：MergeA/MergeB 都实现 Root 与 Sub，Sub extends Root。
        S5eSub chosen = null;
        if (first) {
            chosen = new S5eA();
        } else {
            chosen = new S5eB();
        }
        System.out.println(chosen.id());

        // 2) 数组汇合（if/else 分支与三元赋值）：接口元素、公共父类、混合原始数组。
        S5eSub[] items = null;
        if (first) {
            items = new S5eA[1];
        } else {
            items = new S5eB[1];
        }
        items[0] = new S5eA();
        System.out.println(items.length);
        System.out.println(items[0].id());

        S5eRoot[] ternaryItems = first ? new S5eA[1] : new S5eB[1];
        System.out.println(ternaryItems.length);

        S5eBase[] shapes = first ? new S5eCircle[1] : new S5eSquare[1];
        System.out.println(shapes.length);

        Object[] boxes = first ? new S5eCircle[1] : new S5eSquare[1];
        System.out.println(boxes.length);

        Object mixed = first ? new int[1] : new long[1];
        System.out.println(mixed != null);

        Object[] nested = first ? new S5eCircle[1] : new S5eCircle[1][1];
        System.out.println(nested.length);

        // 3) 异常边合并：handler 局部槽来自 try 内不同具体类型/数组类型的路径。
        S5eSub fromCatch = null;
        try {
            if (first) {
                fromCatch = new S5eA();
            } else {
                fromCatch = new S5eB();
            }
            boom(first);
        } catch (RuntimeException e) {
            System.out.println(fromCatch.id());
        }

        S5eRoot[] catchArray = null;
        try {
            if (first) {
                catchArray = new S5eA[1];
            } else {
                catchArray = new S5eB[1];
            }
            boom(first);
        } catch (RuntimeException e) {
            catchArray[0] = new S5eA();
            System.out.println(catchArray.length);
            System.out.println(catchArray[0].id());
        }

        S5eRoot[] finallyArray = null;
        try {
            if (first) {
                finallyArray = new S5eA[1];
            } else {
                finallyArray = new S5eB[1];
            }
            boom(first);
        } catch (RuntimeException e) {
            System.out.println(finallyArray.length);
        } finally {
            System.out.println("finally");
        }
    }
}