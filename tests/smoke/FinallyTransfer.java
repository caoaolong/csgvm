public class FinallyTransfer {
    static int nested() {
        try {
            try {
                return 1;
            } finally {
                System.out.println("inner");
            }
        } finally {
            System.out.println("outer");
        }
    }

    static int overridden() {
        try {
            return 1;
        } finally {
            return 2;
        }
    }

    public static void main(String[] args) {
        System.out.println(nested());
        for (int i = 0; i < 3; i++) {
            try {
                if (i == 1) break;
                System.out.println("body" + i);
            } finally {
                System.out.println("fin" + i);
            }
        }
        for (int i = 0; i < 3; i++) {
            try {
                if (i == 1) continue;
                System.out.println("loop" + i);
            } finally {
                System.out.println("cfin" + i);
            }
        }
        System.out.println(overridden());
    }
}
