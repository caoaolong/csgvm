public class SyntaxFlow {
    static int forContinue() {
        int s = 0;
        for (int i = 0; i < 6; i++) {
            if ((i & 1) == 0) continue;
            s += i * i;
        }
        return s;
    }

    static int whileContinue() {
        int i = 0;
        int s = 0;
        while (i < 6) {
            i++;
            if (i == 3) continue;
            s += i;
        }
        return s;
    }

    static int doSum() {
        int i = 0;
        int s = 0;
        do {
            s += i;
            i++;
        } while (i < 4);
        return s;
    }

    static int labeled() {
        int s = 0;
        outer:
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                if (j == 1) continue outer;
                if (i == 2) break outer;
                s += 1;
            }
        }
        return s;
    }

    static int labeledBlock() {
        int s = 0;
        done: {
            s = 5;
            if (s > 0) break done;
            s = 9;
        }
        return s;
    }

    static int singleBodies(boolean b) {
        int s = 0;
        if (b)
            s += 1;
        else
            s += 2;
        while (s < 5)
            s++;
        for (int i = 0; i < 3; i++)
            s++;
        if (b) ;
        return s;
    }

    public static void main(String[] args) {
        System.out.println(forContinue());
        System.out.println(whileContinue());
        System.out.println(doSum());
        System.out.println(labeled());
        System.out.println(labeledBlock());
        System.out.println(singleBodies(true));
        System.out.println(singleBodies(false));
    }
}